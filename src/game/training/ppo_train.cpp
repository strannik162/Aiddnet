/* Полный цикл обучения PPO на C++: без Python и torch.

   Мастер (этот exe) слушает TCP-порт, поднимает N процессов DDNet-Trainer.exe
   с ключом --ipc, обменивается с ними действиями/наблюдениями (протокол TTRN),
   сам считает сеть, сэмплирует действия, копит роллаут, считает GAE и делает
   PPO-обновление (backprop в ppo_core.h), держит лигу соперников, сохраняет
   чекпоинты и экспортирует ai_policy.bin для сервера.

   Запуск:
     DDNet-PPO.exe --map block --workers 12 --minutes 0
     DDNet-PPO.exe --map block --workers 12 --minutes 60 --fresh
*/

#include "ppo_batch.h"
#include "ppo_core.h"

#include <omp.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#if defined(CONF_FAMILY_WINDOWS)
	#define WIN32_LEAN_AND_MEAN
	#include <windows.h>
	#include <winsock2.h>
	#include <ws2tcpip.h>
	#pragma comment(lib, "ws2_32.lib")
typedef SOCKET TrainSocket;
	#define TRAIN_INVALID_SOCKET INVALID_SOCKET
#else
	#include <arpa/inet.h>
	#include <netinet/in.h>
	#include <netinet/tcp.h>
	#include <sys/socket.h>
	#include <unistd.h>
typedef int TrainSocket;
	#define TRAIN_INVALID_SOCKET (-1)
#endif

using namespace Ppo;

static constexpr int NUM_AGENTS = 2;
static constexpr int NUM_HEADS = 6;
static constexpr int NUM_SCALARS = 36;
static constexpr int GRID_CELLS = 961;
static constexpr int GRID_INPUTS = GRID_CELLS * 4;
static constexpr int HEAD_SIZES[NUM_HEADS] = {3, 2, 2, 2, 36, 2};
static constexpr int MAX_LEAGUE = 8;
static constexpr int MAX_HIDDEN = 512;

static constexpr int PROTOCOL_MAGIC = 0x4E525454;
static constexpr int MSG_HELLO = 1;
static constexpr int MSG_STEP = 2;
static constexpr int MSG_ACTIONS = 3;
static constexpr int MSG_QUIT = 5;
static constexpr int MSG_RESET = 4;

enum
{
	GB_SOLID = 1 << 0,
	GB_NOHOOK = 1 << 1,
	GB_FREEZE = 1 << 2,
	GB_DEATH = 1 << 3,
	GB_DEEP_FREEZE = 1 << 4,
	GB_OPPONENT = 1 << 6,
	GB_LIVE_FREEZE = 1 << 7,
};
static const unsigned int MASK_SOLID = GB_SOLID | GB_NOHOOK;
static const unsigned int MASK_NOHOOK = GB_NOHOOK;
static const unsigned int MASK_HAZARD = GB_FREEZE | GB_DEATH | GB_DEEP_FREEZE | GB_LIVE_FREEZE;
static const unsigned int MASK_OPPONENT = GB_OPPONENT;

struct SMsgHeader
{
	int m_Magic;
	int m_Type;
	int m_Size;
};

struct SHello
{
	int m_Version;
	int m_NumAgents;
	int m_NumHeads;
	int m_aHeadSizes[NUM_HEADS];
	int m_NumScalars;
	int m_GridCells;
	int m_FrameSkip;
	int m_MaxEpisodeTicks;
	char m_aMapName[64];
};

struct SOptions
{
	std::string m_Map = "block";
	std::string m_ExePath;
	std::string m_CheckpointDir = "ai_sumo/checkpoints";
	std::string m_ExportPath;
	int m_Workers = 12;
	double m_Minutes = 0.0;
	long long m_TotalSteps = 0;
	int m_Seed = 1;
	int m_NetPortBase = 8400;
	int m_FrameSkip = 2;
	int m_MaxTicks = 500;
	float m_Shaping = 1.0f;
	int m_LeagueSize = 4;
	int m_OpponentUpdate = 10;
	float m_MirrorChance = 0.0f;
	std::string m_GhostPolicy;
	float m_GhostMix = 0.0f;
	int m_Epochs = 3;
	int m_Minibatch = 1024;
	int m_Rollout = 192;
	float m_Lr = 2e-4f;
	float m_Gamma = 0.99f;
	float m_Lam = 0.95f;
	float m_Clip = 0.2f;
	float m_VfCoef = 0.5f;
	float m_EntCoef = 0.01f;
	float m_MaxGradNorm = 0.5f;
	int m_UpdateThreads = 8;
	int m_SaveEvery = 10;
	int m_PrintEvery = 5;
	bool m_Fresh = false;
	bool m_Memory = true;
	float m_LongDecay = 0.995f;
};

static SOptions g_Opt;
static bool g_CheckBatch = false;
static std::atomic<bool> g_Stop(false);

static BOOL WINAPI CtrlHandler(DWORD Type)
{
	if(Type == CTRL_C_EVENT || Type == CTRL_BREAK_EVENT || Type == CTRL_CLOSE_EVENT)
	{
		g_Stop = true;
		return TRUE;
	}
	return FALSE;
}

static bool SendAll(TrainSocket Sock, const void *pData, int Size)
{
	const char *p = static_cast<const char *>(pData);
	while(Size > 0)
	{
		const int Sent = send(Sock, p, Size, 0);
		if(Sent <= 0)
			return false;
		p += Sent;
		Size -= Sent;
	}
	return true;
}

static bool RecvAll(TrainSocket Sock, void *pData, int Size)
{
	char *p = static_cast<char *>(pData);
	while(Size > 0)
	{
		const int Received = recv(Sock, p, Size, 0);
		if(Received <= 0)
			return false;
		p += Received;
		Size -= Received;
	}
	return true;
}

struct SWorker
{
	TrainSocket m_Sock = TRAIN_INVALID_SOCKET;
#if defined(CONF_FAMILY_WINDOWS)
	PROCESS_INFORMATION m_Proc = {};
#endif
	SHello m_Hello = {};
	int m_Index = 0;
};

static bool SpawnTrainer(SWorker &W, int Port)
{
#if defined(CONF_FAMILY_WINDOWS)
	char aArgs[1024];
	std::snprintf(aArgs, sizeof(aArgs),
		"--map \"%s\" --ipc 127.0.0.1:%d --netport %d --frameskip %d --max-ticks %d --shaping %.3f --seed %d --random-spawn 1",
		g_Opt.m_Map.c_str(), Port, g_Opt.m_NetPortBase + W.m_Index,
		g_Opt.m_FrameSkip, g_Opt.m_MaxTicks, g_Opt.m_Shaping, g_Opt.m_Seed + W.m_Index + 1);

	STARTUPINFOA Si;
	ZeroMemory(&Si, sizeof(Si));
	Si.cb = sizeof(Si);
	Si.dwFlags = STARTF_USESHOWWINDOW;
	Si.wShowWindow = SW_HIDE;
	if(!CreateProcessA(g_Opt.m_ExePath.c_str(), aArgs, nullptr, nullptr, FALSE,
		   CREATE_NO_WINDOW, nullptr, nullptr, &Si, &W.m_Proc))
	{
		std::printf("[!] не удалось запустить %s (ошибка %lu)\n", g_Opt.m_ExePath.c_str(), GetLastError());
		return false;
	}
	return true;
#else
	(void)W;
	(void)Port;
	return false;
#endif
}

static void KillWorker(SWorker &W)
{
	if(W.m_Sock != TRAIN_INVALID_SOCKET)
	{
		SMsgHeader Header = {PROTOCOL_MAGIC, MSG_QUIT, 0};
		SendAll(W.m_Sock, &Header, sizeof(Header));
#if defined(CONF_FAMILY_WINDOWS)
		closesocket(W.m_Sock);
#else
		close(W.m_Sock);
#endif
		W.m_Sock = TRAIN_INVALID_SOCKET;
	}
#if defined(CONF_FAMILY_WINDOWS)
	if(W.m_Proc.hProcess)
	{
		WaitForSingleObject(W.m_Proc.hProcess, 2000);
		TerminateProcess(W.m_Proc.hProcess, 0);
		CloseHandle(W.m_Proc.hProcess);
		CloseHandle(W.m_Proc.hThread);
		W.m_Proc.hProcess = nullptr;
	}
#endif
}

// ---------------------------------------------------------------------------
// Список тензоров (порядок важен для сохранения и экспорта)
// ---------------------------------------------------------------------------
static void ParamList(SParams &P, std::vector<std::vector<float> *> &vOut)
{
	vOut.clear();
	vOut.push_back(&P.m_FcGridW);
	vOut.push_back(&P.m_FcGridB);
	vOut.push_back(&P.m_FcScalW);
	vOut.push_back(&P.m_FcScalB);
	vOut.push_back(&P.m_TrunkW);
	vOut.push_back(&P.m_TrunkB);
	vOut.push_back(&P.m_GruWIh);
	vOut.push_back(&P.m_GruWHh);
	vOut.push_back(&P.m_GruBIh);
	vOut.push_back(&P.m_GruBHh);
	vOut.push_back(&P.m_ValueW);
	vOut.push_back(&P.m_ValueB);
	for(auto &v : P.m_HeadW)
		vOut.push_back(&v);
	for(auto &v : P.m_HeadB)
		vOut.push_back(&v);
}

static bool SaveCheckpoint(const char *pPath, const SShape &Shape, const SParams &P, int64_t Iteration, int64_t Decisions)
{
	std::FILE *pFile = std::fopen(pPath, "wb");
	if(pFile == nullptr)
		return false;
	const int Magic = 0x50504F43; // 'CPPO'
	std::fwrite(&Magic, sizeof(int), 1, pFile);
	std::fwrite(&Shape.m_GridInputs, sizeof(int), 1, pFile);
	std::fwrite(&Shape.m_NumScalars, sizeof(int), 1, pFile);
	std::fwrite(&Shape.m_Hidden, sizeof(int), 1, pFile);
	std::fwrite(&Shape.m_NumHeads, sizeof(int), 1, pFile);
	std::fwrite(Shape.m_aHeadSizes, sizeof(int), NUM_HEADS, pFile);
	const int Memory = Shape.m_Memory ? 1 : 0;
	std::fwrite(&Memory, sizeof(int), 1, pFile);
	std::fwrite(&Shape.m_LongDecay, sizeof(float), 1, pFile);
	std::fwrite(&Iteration, sizeof(int64_t), 1, pFile);
	std::fwrite(&Decisions, sizeof(int64_t), 1, pFile);
	SParams Copy = P;
	std::vector<std::vector<float> *> vList;
	ParamList(Copy, vList);
	for(auto *p : vList)
	{
		const int Count = int(p->size());
		std::fwrite(&Count, sizeof(int), 1, pFile);
		std::fwrite(p->data(), sizeof(float), size_t(Count), pFile);
	}
	std::fclose(pFile);
	return true;
}

static bool LoadCheckpoint(const char *pPath, SShape &Shape, SParams &P, int64_t &Iteration, int64_t &Decisions)
{
	std::FILE *pFile = std::fopen(pPath, "rb");
	if(pFile == nullptr)
		return false;
	int Magic = 0;
	if(std::fread(&Magic, sizeof(int), 1, pFile) != 1 || Magic != 0x50504F43)
	{
		std::fclose(pFile);
		return false;
	}
	std::fread(&Shape.m_GridInputs, sizeof(int), 1, pFile);
	std::fread(&Shape.m_NumScalars, sizeof(int), 1, pFile);
	std::fread(&Shape.m_Hidden, sizeof(int), 1, pFile);
	std::fread(&Shape.m_NumHeads, sizeof(int), 1, pFile);
	std::fread(Shape.m_aHeadSizes, sizeof(int), NUM_HEADS, pFile);
	int Memory = 1;
	std::fread(&Memory, sizeof(int), 1, pFile);
	Shape.m_Memory = Memory != 0;
	std::fread(&Shape.m_LongDecay, sizeof(float), 1, pFile);
	std::fread(&Iteration, sizeof(int64_t), 1, pFile);
	std::fread(&Decisions, sizeof(int64_t), 1, pFile);
	std::mt19937 Rng(1);
	P.Init(Shape, Rng);
	std::vector<std::vector<float> *> vList;
	ParamList(P, vList);
	for(auto *p : vList)
	{
		int Count = 0;
		if(std::fread(&Count, sizeof(int), 1, pFile) != 1)
		{
			std::fclose(pFile);
			return false;
		}
		p->resize(size_t(Count));
		if(Count > 0 && std::fread(p->data(), sizeof(float), size_t(Count), pFile) != size_t(Count))
		{
			std::fclose(pFile);
			return false;
		}
	}
	std::fclose(pFile);
	return true;
}

static bool ExportPolicy(const char *pPath, const SShape &Shape, const SParams &P)
{
	std::FILE *pFile = std::fopen(pPath, "wb");
	if(pFile == nullptr)
		return false;
	std::fwrite("DAIP", 1, 4, pFile);
	const int Version = Shape.m_Memory ? 3 : 2;
	const int FrameSkip = g_Opt.m_FrameSkip;
	std::fwrite(&Version, sizeof(int), 1, pFile);
	std::fwrite(&Shape.m_NumScalars, sizeof(int), 1, pFile);
	std::fwrite(&Shape.m_Hidden, sizeof(int), 1, pFile);
	std::fwrite(&Shape.m_NumHeads, sizeof(int), 1, pFile);
	std::fwrite(&FrameSkip, sizeof(int), 1, pFile);
	std::fwrite(Shape.m_aHeadSizes, sizeof(int), NUM_HEADS, pFile);
	if(Shape.m_Memory)
		std::fwrite(&Shape.m_LongDecay, sizeof(float), 1, pFile);

	SParams Copy = P;
	std::vector<std::vector<float> *> vList;
	ParamList(Copy, vList);
	// Первые 12 — базовые слои (в нужном порядке), дальше чередование headW/headB.
	for(size_t i = 0; i < 12 && i < vList.size(); i++)
	{
		if(Shape.m_Memory || (i != 6 && i != 7 && i != 8 && i != 9))
			std::fwrite(vList[i]->data(), sizeof(float), vList[i]->size(), pFile);
	}
	const size_t Base = 12;
	const size_t HeadStart = Base + 0;
	const size_t HeadBStart = HeadStart + size_t(Shape.m_NumHeads);
	for(int h = 0; h < Shape.m_NumHeads; h++)
	{
		const std::vector<float> &W = *vList[HeadStart + size_t(h)];
		const std::vector<float> &B = *vList[HeadBStart + size_t(h)];
		std::fwrite(W.data(), sizeof(float), W.size(), pFile);
		std::fwrite(B.data(), sizeof(float), B.size(), pFile);
	}
	std::fclose(pFile);
	return true;
}

// ---------------------------------------------------------------------------
// Наблюдение -> плоскости
// ---------------------------------------------------------------------------
static void ExpandGrid(const unsigned char *pCodes, float *pOut)
{
	for(int c = 0; c < GRID_CELLS; c++)
	{
		const unsigned int Code = pCodes[c];
		pOut[c * 4 + 0] = (Code & MASK_SOLID) ? 1.0f : 0.0f;
		pOut[c * 4 + 1] = (Code & MASK_NOHOOK) ? 1.0f : 0.0f;
		pOut[c * 4 + 2] = (Code & MASK_HAZARD) ? 1.0f : 0.0f;
		pOut[c * 4 + 3] = (Code & MASK_OPPONENT) ? 1.0f : 0.0f;
	}
}

static void SampleActions(const float *pOut, std::mt19937 &Rng, int *pActions, float &Logp)
{
	int Offset = 0;
	Logp = 0.0f;
	std::uniform_real_distribution<float> Uni(0.0f, 1.0f);
	for(int h = 0; h < NUM_HEADS; h++)
	{
		const int N = HEAD_SIZES[h];
		float aProb[64];
		float MaxL = pOut[Offset];
		for(int i = 1; i < N; i++)
			MaxL = std::max(MaxL, pOut[Offset + i]);
		float Sum = 0.0f;
		for(int i = 0; i < N; i++)
		{
			aProb[i] = std::exp(pOut[Offset + i] - MaxL);
			Sum += aProb[i];
		}
		for(int i = 0; i < N; i++)
			aProb[i] /= Sum;

		const float u = Uni(Rng);
		float Acc = 0.0f;
		int Chosen = N - 1;
		for(int i = 0; i < N; i++)
		{
			Acc += aProb[i];
			if(u <= Acc)
			{
				Chosen = i;
				break;
			}
		}
		pActions[h] = Chosen;
		Logp += std::log(aProb[Chosen] + 1e-8f);
		Offset += N;
	}
}

// ---------------------------------------------------------------------------
// Роллаут
// ---------------------------------------------------------------------------
struct SRollout
{
	int m_T = 0, m_W = 0, m_H = 0;
	std::vector<float> m_aScalars, m_aHShort, m_aHLong, m_aLogp, m_aValue, m_aReward, m_aAdv, m_aRet;
	std::vector<unsigned char> m_aGrid, m_aDone;
	std::vector<int> m_aActions;

	void Resize(int T, int W, int H)
	{
		m_T = T;
		m_W = W;
		m_H = H;
		const size_t N = size_t(T) * W;
		m_aScalars.assign(N * NUM_SCALARS, 0.0f);
		m_aGrid.assign(N * GRID_CELLS, 0);
		m_aHShort.assign(N * size_t(H), 0.0f);
		m_aHLong.assign(N * size_t(H), 0.0f);
		m_aLogp.assign(N, 0.0f);
		m_aValue.assign(N, 0.0f);
		m_aReward.assign(N, 0.0f);
		m_aAdv.assign(N, 0.0f);
		m_aRet.assign(N, 0.0f);
		m_aDone.assign(N, 0);
		m_aActions.assign(N * NUM_HEADS, 0);
	}
};

// ---------------------------------------------------------------------------
// Простая статистика
// ---------------------------------------------------------------------------
struct SStats
{
	long long m_Decisions = 0;
	long long m_Ticks = 0;
	long long m_Episodes = 0;
	long long m_Timeouts = 0;
	long long m_Wins = 0;
	double m_SumLen = 0.0;
	void ResetWindow()
	{
		m_Episodes = 0;
		m_Timeouts = 0;
		m_Wins = 0;
		m_SumLen = 0.0;
	}
};

// ---------------------------------------------------------------------------
// PPO-обновление
// ---------------------------------------------------------------------------
struct SUpdateStats
{
	float m_PiLoss = 0.0f;
	float m_VLoss = 0.0f;
	float m_Entropy = 0.0f;
	float m_Kl = 0.0f;
	float m_ClipFrac = 0.0f;
};

static void ReduceGrads(const SShape &Shape, SParams &P, std::vector<SGrads> &aThreads, SGrads &Out)
{
	Out.m_G = P;
	Out.Zero(Shape);
	std::vector<std::vector<float> *> vOut, vTmp;
	ParamList(Out.m_G, vOut);
	for(auto &Thread : aThreads)
	{
		vTmp.clear();
		ParamList(Thread.m_G, vTmp);
		for(size_t t = 0; t < vOut.size(); t++)
		{
			float *pDst = (*vOut[t]).data();
			const float *pSrc = (*vTmp[t]).data();
			const size_t n = (*vOut[t]).size();
			for(size_t i = 0; i < n; i++)
				pDst[i] += pSrc[i];
		}
		Thread.Zero(Shape);
	}
}

static SUpdateStats UpdatePolicy(const SShape &Shape, SParams &P, CAdam &Adam, SRollout &R,
	const SOptions &Opt, std::mt19937 &Rng, int Threads, SBatchWork &Work)
{
	SUpdateStats Stats;
	const int H = Shape.m_Hidden;
	const int Total = Shape.OutSize();
	const int Samples = R.m_T * R.m_W;
	const int MB = std::max(1, std::min(Opt.m_Minibatch, Samples));

	std::vector<int> aOrder;
	aOrder.resize(size_t(Samples));
	for(int i = 0; i < Samples; i++)
		aOrder[size_t(i)] = i;

	std::vector<float> aGrid, aScal, aHS, aHL, aOut, aDOut;
	aGrid.resize(size_t(MB) * GRID_INPUTS);
	aScal.resize(size_t(MB) * NUM_SCALARS);
	aHS.resize(size_t(MB) * size_t(H));
	aHL.resize(size_t(MB) * size_t(H));
	aOut.resize(size_t(MB) * size_t(Total));
	aDOut.resize(size_t(MB) * size_t(Total));

	SGrads G;
	G.m_G = P;
	G.Zero(Shape);

	double SumV = 0, SumEnt = 0, SumKl = 0, SumClip = 0, SumPi = 0;
	int Counted = 0;

	for(int Epoch = 0; Epoch < Opt.m_Epochs; Epoch++)
	{
		std::shuffle(aOrder.begin(), aOrder.end(), Rng);
		for(int Start = 0; Start < Samples; Start += MB)
		{
			const int B = std::min(MB, Samples - Start);
			if(B < 2)
				continue;
			const float InvB = 1.0f / float(B);

			for(int b = 0; b < B; b++)
			{
				const int idx = aOrder[size_t(Start + b)];
				ExpandGrid(&R.m_aGrid[size_t(idx) * GRID_CELLS], &aGrid[size_t(b) * GRID_INPUTS]);
				std::memcpy(&aScal[size_t(b) * NUM_SCALARS], &R.m_aScalars[size_t(idx) * NUM_SCALARS], sizeof(float) * NUM_SCALARS);
				std::memcpy(&aHS[size_t(b) * size_t(H)], &R.m_aHShort[size_t(idx) * size_t(H)], sizeof(float) * size_t(H));
				std::memcpy(&aHL[size_t(b) * size_t(H)], &R.m_aHLong[size_t(idx) * size_t(H)], sizeof(float) * size_t(H));
			}

			ForwardBatch(Shape, P, Work, B, aGrid.data(), aScal.data(), aHS.data(), aHL.data(),
				aOut.data(), nullptr, Threads);

			// производные по выходам (по семплам, дёшево) + метрики
			std::vector<double> aKl(size_t(B), 0.0), aEnt(size_t(B), 0.0), aClip(size_t(B), 0.0), aV(size_t(B), 0.0);
			for(int b = 0; b < B; b++)
			{
				const int idx = aOrder[size_t(Start + b)];
				const float *pO = &aOut[size_t(b) * Total];
				float *pD = &aDOut[size_t(b) * Total];
				std::memset(pD, 0, sizeof(float) * size_t(Total));

				float NewLogp = 0.0f;
				float Entropy = 0.0f;
				int Offset = 0;
				for(int h = 0; h < NUM_HEADS; h++)
				{
					const int N = HEAD_SIZES[h];
					float aP[64];
					float MaxL = pO[Offset];
					for(int i = 1; i < N; i++)
						MaxL = std::max(MaxL, pO[Offset + i]);
					float S = 0.0f;
					for(int i = 0; i < N; i++)
					{
						aP[i] = std::exp(pO[Offset + i] - MaxL);
						S += aP[i];
					}
					for(int i = 0; i < N; i++)
						aP[i] /= S;
					const int Chosen = R.m_aActions[size_t(idx) * NUM_HEADS + h];
					NewLogp += std::log(aP[Chosen] + 1e-8f);
					for(int i = 0; i < N; i++)
						if(aP[i] > 0.0f)
							Entropy -= aP[i] * std::log(aP[i] + 1e-8f);
					Offset += N;
				}

				const float OldLogp = R.m_aLogp[size_t(idx)];
				const float Adv = R.m_aAdv[size_t(idx)];
				const float Ratio = std::exp(NewLogp - OldLogp);
				const float ClipHi = 1.0f + Opt.m_Clip;
				const float ClipLo = 1.0f - Opt.m_Clip;
				const float Clipped = std::min(std::max(Ratio, ClipLo), ClipHi);
				const bool UnclippedActive = (Ratio * Adv) <= (Clipped * Adv);
				const float dLogp = UnclippedActive ? (-Adv * Ratio * InvB) : 0.0f;

				Offset = 0;
				for(int h = 0; h < NUM_HEADS; h++)
				{
					const int N = HEAD_SIZES[h];
					float aP[64];
					float MaxL = pO[Offset];
					for(int i = 1; i < N; i++)
						MaxL = std::max(MaxL, pO[Offset + i]);
					float S = 0.0f;
					for(int i = 0; i < N; i++)
					{
						aP[i] = std::exp(pO[Offset + i] - MaxL);
						S += aP[i];
					}
					for(int i = 0; i < N; i++)
						aP[i] /= S;
					const int Chosen = R.m_aActions[size_t(idx) * NUM_HEADS + h];
					for(int i = 0; i < N; i++)
					{
						const float OneHot = (i == Chosen) ? 1.0f : 0.0f;
						float g = dLogp * (OneHot - aP[i]);
						g += Opt.m_EntCoef * aP[i] * (std::log(aP[i] + 1e-8f) + Entropy) * InvB;
						pD[Offset + i] = g;
					}
					Offset += N;
				}

				const float V = pO[Total - 1];
				const float Ret = R.m_aRet[size_t(idx)];
				pD[Total - 1] = Opt.m_VfCoef * (V - Ret) * InvB;

				aKl[size_t(b)] = double((Ratio - 1.0f) - std::log(Ratio + 1e-8f));
				aEnt[size_t(b)] = double(Entropy);
				aClip[size_t(b)] = (std::fabs(Ratio - 1.0f) > Opt.m_Clip) ? 1.0 : 0.0;
				aV[size_t(b)] = 0.5 * double((V - Ret) * (V - Ret));
			}

			G.Zero(Shape);
			BackwardBatch(Shape, P, Work, B, aGrid.data(), aScal.data(), aHS.data(), aDOut.data(), G, Threads);
			float Norm = 0.0f;
			Adam.Step(P, G, Opt.m_MaxGradNorm, Norm);
			BuildOutMatrix(Shape, P, Work, Threads);

			for(int b = 0; b < B; b++)
			{
				SumKl += aKl[size_t(b)];
				SumEnt += aEnt[size_t(b)];
				SumClip += aClip[size_t(b)];
				SumV += aV[size_t(b)];
				Counted++;
			}
			(void)SumPi;
		}
	}

	const double Inv = 1.0 / double(std::max(1, Counted));
	Stats.m_VLoss = float(SumV * Inv);
	Stats.m_Entropy = float(SumEnt * Inv);
	Stats.m_Kl = float(SumKl * Inv);
	Stats.m_ClipFrac = float(SumClip * Inv);
	return Stats;
}

static int RunBatchCheck(const SShape &Shape, SParams &P)
{
	const int B = 8;
	const int H = Shape.m_Hidden;
	const int Total = Shape.OutSize();
	const int GI = Shape.m_GridInputs;
	std::mt19937 Rng(7);
	std::uniform_real_distribution<float> U(0.0f, 1.0f);

	std::vector<float> aGrid, aScal, aHS, aHL, aDOut;
	aGrid.resize(size_t(B) * GI);
	aScal.resize(size_t(B) * NUM_SCALARS);
	aHS.resize(size_t(B) * size_t(H));
	aHL.resize(size_t(B) * size_t(H));
	aDOut.resize(size_t(B) * size_t(Total));
	for(auto *v : {&aGrid, &aScal, &aHS, &aHL, &aDOut})
		for(auto &x : *v)
			x = U(Rng);

	SBatchWork Work;
	Work.Ensure(B, H, Total);
	BuildOutMatrix(Shape, P, Work, 4);

	std::vector<float> aOutB(size_t(B) * size_t(Total)), aHNewB(size_t(B) * size_t(H));
	ForwardBatch(Shape, P, Work, B, aGrid.data(), aScal.data(), aHS.data(), aHL.data(),
		aOutB.data(), aHNewB.data(), 4);

	double MaxOut = 0.0, MaxH = 0.0;
	for(int b = 0; b < B; b++)
	{
		SForward F;
		Forward(Shape, P, &aGrid[size_t(b) * GI], &aScal[size_t(b) * NUM_SCALARS],
			&aHS[size_t(b) * H], &aHL[size_t(b) * H], F);
		for(int o = 0; o < Total; o++)
			MaxOut = std::max(MaxOut, std::fabs(double(F.m_aOut[size_t(o)] - aOutB[size_t(b) * Total + o])));
		for(int i = 0; i < H; i++)
		{
			const float NewH = F.m_aFeat[size_t(i)] - F.m_aTrunk[size_t(i)];
			MaxH = std::max(MaxH, std::fabs(double(NewH - aHNewB[size_t(b) * size_t(H) + i])));
		}
	}

	SGrads G1, G2;
	G1.m_G = P;
	G1.Zero(Shape);
	G2.m_G = P;
	G2.Zero(Shape);
	for(int b = 0; b < B; b++)
	{
		SForward F;
		Forward(Shape, P, &aGrid[size_t(b) * GI], &aScal[size_t(b) * NUM_SCALARS],
			&aHS[size_t(b) * H], &aHL[size_t(b) * H], F);
		Backward(Shape, P, &aGrid[size_t(b) * GI], &aScal[size_t(b) * NUM_SCALARS],
			&aHS[size_t(b) * H], &aHL[size_t(b) * H], F, &aDOut[size_t(b) * Total], G1);
	}
	BackwardBatch(Shape, P, Work, B, aGrid.data(), aScal.data(), aHS.data(), aDOut.data(), G2, 4);

	std::vector<std::vector<float> *> vA, vB;
	ParamList(G1.m_G, vA);
	ParamList(G2.m_G, vB);
	double MaxG = 0.0, MaxScale = 0.0;
	for(size_t t = 0; t < vA.size(); t++)
		for(size_t i = 0; i < vA[t]->size(); i++)
		{
			MaxG = std::max(MaxG, std::fabs(double((*vA[t])[i] - (*vB[t])[i])));
			MaxScale = std::max(MaxScale, std::fabs(double((*vA[t])[i])));
		}

	std::printf("\n=== сверка батча с пошаговым расчётом ===\n");
	std::printf("выходы:    %.3e\nсостояние: %.3e\nградиенты: %.3e (масштаб %.3e)\n", MaxOut, MaxH, MaxG, MaxScale);
	const bool Ok = MaxOut < 1e-4 && MaxH < 1e-4 && MaxG < 1e-3 * std::max(1.0, MaxScale);
	std::printf("%s\n", Ok ? "РЕЗУЛЬТАТ: батч совпадает с пошаговым" : "РЕЗУЛЬТАТ: РАСХОЖДЕНИЕ");
	return Ok ? 0 : 1;
}
static void ParseArgs(int argc, char **argv)
{
	for(int i = 1; i < argc; i++)
	{
		const std::string a = argv[i];
		auto Next = [&]() -> std::string { return (i + 1 < argc) ? std::string(argv[++i]) : std::string(); };
		if(a == "--map")
			g_Opt.m_Map = Next();
		else if(a == "--exe")
			g_Opt.m_ExePath = Next();
		else if(a == "--checkpoint-dir")
			g_Opt.m_CheckpointDir = Next();
		else if(a == "--export")
			g_Opt.m_ExportPath = Next();
		else if(a == "--workers")
			g_Opt.m_Workers = std::stoi(Next());
		else if(a == "--minutes")
			g_Opt.m_Minutes = std::stod(Next());
		else if(a == "--total-steps")
			g_Opt.m_TotalSteps = std::stoll(Next());
		else if(a == "--seed")
			g_Opt.m_Seed = std::stoi(Next());
		else if(a == "--netport-base")
			g_Opt.m_NetPortBase = std::stoi(Next());
		else if(a == "--frameskip")
			g_Opt.m_FrameSkip = std::stoi(Next());
		else if(a == "--max-ticks")
			g_Opt.m_MaxTicks = std::stoi(Next());
		else if(a == "--shaping")
			g_Opt.m_Shaping = std::stof(Next());
		else if(a == "--league-size")
			g_Opt.m_LeagueSize = std::stoi(Next());
		else if(a == "--opponent-update")
			g_Opt.m_OpponentUpdate = std::stoi(Next());
		else if(a == "--mirror-chance")
			g_Opt.m_MirrorChance = std::stof(Next());
		else if(a == "--ghost-policy")
			g_Opt.m_GhostPolicy = Next();
		else if(a == "--ghost-mix")
			g_Opt.m_GhostMix = std::stof(Next());
		else if(a == "--epochs")
			g_Opt.m_Epochs = std::stoi(Next());
		else if(a == "--minibatch")
			g_Opt.m_Minibatch = std::stoi(Next());
		else if(a == "--rollout")
			g_Opt.m_Rollout = std::stoi(Next());
		else if(a == "--lr")
			g_Opt.m_Lr = std::stof(Next());
		else if(a == "--clip")
			g_Opt.m_Clip = std::stof(Next());
		else if(a == "--update-threads")
			g_Opt.m_UpdateThreads = std::stoi(Next());
		else if(a == "--save-every")
			g_Opt.m_SaveEvery = std::stoi(Next());
		else if(a == "--print-every")
			g_Opt.m_PrintEvery = std::stoi(Next());
		else if(a == "--memory")
			g_Opt.m_Memory = std::stoi(Next()) != 0;
		else if(a == "--long-decay")
			g_Opt.m_LongDecay = std::stof(Next());
		else if(a == "--check-batch")
			g_CheckBatch = true;
		else if(a == "--fresh")
			g_Opt.m_Fresh = true;
	}
}


// ---------------------------------------------------------------------------
// Обмен с воркерами
// ---------------------------------------------------------------------------
struct SWorkerObs
{
	float m_aScalars[NUM_AGENTS][NUM_SCALARS];
	unsigned char m_aGrid[NUM_AGENTS][GRID_CELLS];
};

static bool SendActions(SWorker &W, const int aActions[NUM_AGENTS][NUM_HEADS])
{
	SMsgHeader Header;
	Header.m_Magic = PROTOCOL_MAGIC;
	Header.m_Type = MSG_ACTIONS;
	Header.m_Size = int(sizeof(int) * NUM_AGENTS * NUM_HEADS);
	int aPayload[NUM_AGENTS][NUM_HEADS];
	std::memcpy(aPayload, aActions, sizeof(aPayload));
	char aBuf[sizeof(SMsgHeader) + sizeof(aPayload)];
	std::memcpy(aBuf, &Header, sizeof(Header));
	std::memcpy(aBuf + sizeof(Header), aPayload, sizeof(aPayload));
	return SendAll(W.m_Sock, aBuf, int(sizeof(aBuf)));
}

struct SStepReply
{
	int m_Done = 0, m_Timeout = 0, m_Winner = -1, m_EpisodeTicks = 0, m_EpisodeIndex = 0, m_Ticks = 0;
	float m_aReward[NUM_AGENTS] = {0.0f, 0.0f};
};

static bool RecvStep(SWorker &W, SWorkerObs &Obs, SStepReply &Reply)
{
	SMsgHeader Header;
	if(!RecvAll(W.m_Sock, &Header, sizeof(Header)) || Header.m_Magic != PROTOCOL_MAGIC || Header.m_Type != MSG_STEP)
		return false;
	const int Expected = int(sizeof(int) * 6 + sizeof(float) * 2 +
				 sizeof(float) * NUM_SCALARS * NUM_AGENTS + GRID_CELLS * NUM_AGENTS);
	if(Header.m_Size != Expected)
	{
		std::printf("[!] неожиданный размер STEP: %d (ожидал %d)\n", Header.m_Size, Expected);
		return false;
	}
	std::vector<char> aPayload(size_t(Header.m_Size));
	if(!RecvAll(W.m_Sock, aPayload.data(), Header.m_Size))
		return false;

	const char *p = aPayload.data();
	std::memcpy(&Reply.m_Done, p, sizeof(int));
	p += sizeof(int);
	std::memcpy(&Reply.m_Timeout, p, sizeof(int));
	p += sizeof(int);
	std::memcpy(&Reply.m_Winner, p, sizeof(int));
	p += sizeof(int);
	std::memcpy(&Reply.m_EpisodeTicks, p, sizeof(int));
	p += sizeof(int);
	std::memcpy(&Reply.m_EpisodeIndex, p, sizeof(int));
	p += sizeof(int);
	std::memcpy(&Reply.m_Ticks, p, sizeof(int));
	p += sizeof(int);
	std::memcpy(Reply.m_aReward, p, sizeof(float) * NUM_AGENTS);
	p += sizeof(float) * NUM_AGENTS;
	for(int a = 0; a < NUM_AGENTS; a++)
	{
		std::memcpy(Obs.m_aScalars[a], p, sizeof(float) * NUM_SCALARS);
		p += sizeof(float) * NUM_SCALARS;
		std::memcpy(Obs.m_aGrid[a], p, GRID_CELLS);
		p += GRID_CELLS;
	}
	return true;
}

static bool SendReset(SWorker &W)
{
	SMsgHeader Header;
	Header.m_Magic = PROTOCOL_MAGIC;
	Header.m_Type = MSG_RESET;
	Header.m_Size = 0;
	return SendAll(W.m_Sock, &Header, sizeof(Header));
}

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------
int main(int argc, char **argv)
{
#if defined(CONF_FAMILY_WINDOWS)
	WSADATA Wsa;
	WSAStartup(MAKEWORD(2, 2), &Wsa);
	SetConsoleCtrlHandler(CtrlHandler, TRUE);
#endif
	ParseArgs(argc, argv);

	if(g_Opt.m_ExePath.empty())
	{
#if defined(CONF_FAMILY_WINDOWS)
		char aSelf[MAX_PATH];
		GetModuleFileNameA(nullptr, aSelf, MAX_PATH);
		std::string Self(aSelf);
		const size_t Pos = Self.find_last_of("\\/");
		const std::string Dir = (Pos == std::string::npos) ? std::string(".") : Self.substr(0, Pos);
		g_Opt.m_ExePath = Dir + "/DDNet-Trainer.exe";
		if(g_Opt.m_CheckpointDir == "ai_sumo/checkpoints")
			g_Opt.m_CheckpointDir = Dir + "/../ai_sumo/checkpoints";
		if(g_Opt.m_ExportPath.empty())
			g_Opt.m_ExportPath = Dir + "/ai_policy.bin";
#endif
	}
	if(g_Opt.m_ExportPath.empty())
		g_Opt.m_ExportPath = g_Opt.m_CheckpointDir + "/../ai_policy.bin";

	SShape Shape;
	Shape.m_GridInputs = GRID_INPUTS;
	Shape.m_NumScalars = NUM_SCALARS;
	Shape.m_Hidden = 128;
	Shape.m_NumHeads = NUM_HEADS;
	for(int i = 0; i < NUM_HEADS; i++)
		Shape.m_aHeadSizes[i] = HEAD_SIZES[i];
	Shape.m_Memory = g_Opt.m_Memory;
	Shape.m_LongDecay = g_Opt.m_LongDecay;

	std::mt19937 Rng(unsigned(g_Opt.m_Seed));
	SParams P;
	int64_t Iteration = 0, Decisions = 0;

	const std::string Checkpoint = g_Opt.m_CheckpointDir + "/ppo_cpp.bin";
	bool Loaded = false;
	if(!g_Opt.m_Fresh)
		Loaded = LoadCheckpoint(Checkpoint.c_str(), Shape, P, Iteration, Decisions);
	if(!Loaded)
		P.Init(Shape, Rng);

	std::printf("\n=== DDNet PPO (C++) ===\n");
	std::printf("карта: %s | воркеров: %d | память: %s\n", g_Opt.m_Map.c_str(), g_Opt.m_Workers,
		Shape.m_Memory ? "GRU + долгая" : "нет");
	std::printf("сеть: grid=%d, hidden=%d, параметров: %zu\n", Shape.m_GridInputs, Shape.m_Hidden, P.Count());
	std::printf("старт: %s", Loaded ? "продолжение" : "с нуля");
	if(Loaded)
		std::printf(" (iter %lld, решений %lld)", (long long)Iteration, (long long)Decisions);
	std::printf("\n");

	if(g_CheckBatch)
		return RunBatchCheck(Shape, P);

	CAdam Adam;
	Adam.Init(Shape, g_Opt.m_Lr);

	std::vector<SParams> aLeague;
	if(g_Opt.m_LeagueSize > 0)
	{
		aLeague.resize(size_t(std::min(g_Opt.m_LeagueSize, MAX_LEAGUE)));
		for(auto &Opp : aLeague)
			Opp = P;
	}

	TrainSocket Listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if(Listen == TRAIN_INVALID_SOCKET)
	{
		std::printf("[!] не удалось создать сокет\n");
		return 1;
	}
	int Reuse = 1;
	setsockopt(Listen, SOL_SOCKET, SO_REUSEADDR, (const char *)&Reuse, sizeof(Reuse));
	sockaddr_in Addr;
	std::memset(&Addr, 0, sizeof(Addr));
	Addr.sin_family = AF_INET;
	Addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	Addr.sin_port = 0;
	if(bind(Listen, (sockaddr *)&Addr, sizeof(Addr)) != 0 || listen(Listen, g_Opt.m_Workers + 4) != 0)
	{
		std::printf("[!] не удалось занять порт\n");
		return 1;
	}
	socklen_t AddrLen = sizeof(Addr);
	getsockname(Listen, (sockaddr *)&Addr, &AddrLen);
	const int Port = ntohs(Addr.sin_port);

	std::vector<SWorker> aWorkers;
	aWorkers.resize(size_t(g_Opt.m_Workers));
	for(int i = 0; i < g_Opt.m_Workers; i++)
	{
		aWorkers[size_t(i)].m_Index = i;
		if(!SpawnTrainer(aWorkers[size_t(i)], Port))
		{
			std::printf("[!] воркер %d не запустился\n", i);
			for(auto &Wi : aWorkers)
				KillWorker(Wi);
			return 1;
		}
	}

	int Connected = 0;
	while(Connected < g_Opt.m_Workers && !g_Stop)
	{
		sockaddr_in Cli;
		socklen_t CliLen = sizeof(Cli);
		TrainSocket Sock = accept(Listen, (sockaddr *)&Cli, &CliLen);
		if(Sock == TRAIN_INVALID_SOCKET)
			continue;
		SMsgHeader Header;
		if(!RecvAll(Sock, &Header, sizeof(Header)) || Header.m_Magic != PROTOCOL_MAGIC || Header.m_Type != MSG_HELLO)
			continue;
		SHello Hello;
		if(!RecvAll(Sock, &Hello, sizeof(Hello)))
			continue;
		for(auto &Wi : aWorkers)
		{
			if(Wi.m_Sock == TRAIN_INVALID_SOCKET)
			{
				Wi.m_Sock = Sock;
				Wi.m_Hello = Hello;
				break;
			}
		}
		Connected++;
	}
	std::printf("подключено воркеров: %d\n", Connected);
	if(Connected < g_Opt.m_Workers)
	{
		for(auto &Wi : aWorkers)
			KillWorker(Wi);
		return 1;
	}

	const int H = Shape.m_Hidden;
	const int W = g_Opt.m_Workers;
	SRollout R;
	R.Resize(g_Opt.m_Rollout, W, H);

	std::vector<std::vector<float>> aHS;
	aHS.assign(size_t(W), std::vector<float>(size_t(H), 0.0f));
	std::vector<std::vector<float>> aHL;
	aHL.assign(size_t(W), std::vector<float>(size_t(H), 0.0f));

	const int Total = Shape.OutSize();
	SBatchWork WorkLearn, WorkOpp;
	const int BatchCap = std::max(W, g_Opt.m_Minibatch);
	WorkLearn.Ensure(BatchCap, H, Total);
	WorkOpp.Ensure(W, H, Total);
	BuildOutMatrix(Shape, P, WorkLearn, g_Opt.m_UpdateThreads);
	BuildOutMatrix(Shape, P, WorkOpp, g_Opt.m_UpdateThreads);

	std::vector<float> aGridB, aScalB, aHSB, aHLB, aOutLearn, aHNewBatch;
	std::vector<float> aGridOpp, aScalOpp, aOutOpp, aZeroB;
	aGridB.resize(size_t(W) * GRID_INPUTS);
	aScalB.resize(size_t(W) * NUM_SCALARS);
	aHSB.resize(size_t(W) * size_t(H));
	aHLB.resize(size_t(W) * size_t(H));
	aOutLearn.resize(size_t(W) * size_t(Total));
	aHNewBatch.resize(size_t(W) * size_t(H));
	aGridOpp.resize(size_t(W) * GRID_INPUTS);
	aScalOpp.resize(size_t(W) * NUM_SCALARS);
	aOutOpp.resize(size_t(W) * size_t(Total));
	aZeroB.resize(size_t(W) * size_t(H), 0.0f);
	std::vector<SWorkerObs> aObs;
	aObs.resize(size_t(W));

	// Начальные наблюдения: RESET -> STEP
	for(int w = 0; w < W; w++)
	{
		if(!SendReset(aWorkers[size_t(w)]))
		{
			std::printf("[!] воркер %d не ответил на сброс\n", w);
			return 1;
		}
		SStepReply Reply;
		if(!RecvStep(aWorkers[size_t(w)], aObs[size_t(w)], Reply))
		{
			std::printf("[!] воркер %d не отдал наблюдение\n", w);
			return 1;
		}
	}

	SStats Stats;
	const auto StartTime = std::chrono::steady_clock::now();
	double LastLogTime = 0.0;
	long long LastLogDecisions = 0;
	long long TotalTicks = 0;
	int aGradCheck = 0;
	(void)aGradCheck;

	float aGrid[GRID_INPUTS];
	float aOut[64];
	float aZeroH[MAX_HIDDEN] = {0.0f};

	while(!g_Stop)
	{
		const double Elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - StartTime).count();
		if(g_Opt.m_Minutes > 0.0 && Elapsed >= g_Opt.m_Minutes * 60.0)
			break;
		if(g_Opt.m_TotalSteps > 0 && Decisions >= g_Opt.m_TotalSteps)
			break;

		// соперник на итерацию
		SParams *pOpp = &P;
		if(!aLeague.empty())
		{
			std::uniform_int_distribution<int> Pick(0, int(aLeague.size()) - 1);
			pOpp = &aLeague[size_t(Pick(Rng))];
		}
		std::uniform_real_distribution<float> Uni01(0.0f, 1.0f);
		if(g_Opt.m_MirrorChance > 0.0f && Uni01(Rng) < g_Opt.m_MirrorChance)
			pOpp = &P;

		R.Resize(g_Opt.m_Rollout, W, H);

		for(int t = 0; t < g_Opt.m_Rollout && !g_Stop; t++)
		{
			const size_t Idx = size_t(t) * size_t(W);
			int aActions[NUM_AGENTS][NUM_HEADS];

			// Батч по всем воркерам: одна матрица весов читается один раз.
			for(int w = 0; w < W; w++)
			{
				SWorkerObs &Obs = aObs[size_t(w)];
				ExpandGrid(Obs.m_aGrid[0], &aGridB[size_t(w) * GRID_INPUTS]);
				std::memcpy(&aScalB[size_t(w) * NUM_SCALARS], Obs.m_aScalars[0], sizeof(float) * NUM_SCALARS);
				std::memcpy(&aHSB[size_t(w) * size_t(H)], aHS[size_t(w)].data(), sizeof(float) * size_t(H));
				std::memcpy(&aHLB[size_t(w) * size_t(H)], aHL[size_t(w)].data(), sizeof(float) * size_t(H));
			}
			ForwardBatch(Shape, P, WorkLearn, W, aGridB.data(), aScalB.data(), aHSB.data(), aHLB.data(),
				aOutLearn.data(), aHNewBatch.data(), g_Opt.m_UpdateThreads);

			// соперник (агент 1): без памяти, батчем по своей матрице
			for(int w = 0; w < W; w++)
			{
				SWorkerObs &Obs = aObs[size_t(w)];
				ExpandGrid(Obs.m_aGrid[1], &aGridOpp[size_t(w) * GRID_INPUTS]);
				std::memcpy(&aScalOpp[size_t(w) * NUM_SCALARS], Obs.m_aScalars[1], sizeof(float) * NUM_SCALARS);
			}
			std::fill(aZeroB.begin(), aZeroB.end(), 0.0f);
			ForwardBatch(Shape, *pOpp, WorkOpp, W, aGridOpp.data(), aScalOpp.data(), aZeroB.data(), aZeroB.data(),
				aOutOpp.data(), nullptr, g_Opt.m_UpdateThreads);

			for(int w = 0; w < W; w++)
			{
				SWorkerObs &Obs = aObs[size_t(w)];

				float Logp = 0.0f;
				SampleActions(&aOutLearn[size_t(w) * size_t(Total)], Rng, aActions[0], Logp);

				std::memcpy(&R.m_aScalars[(Idx + size_t(w)) * NUM_SCALARS], Obs.m_aScalars[0], sizeof(float) * NUM_SCALARS);
				std::memcpy(&R.m_aGrid[(Idx + size_t(w)) * GRID_CELLS], Obs.m_aGrid[0], GRID_CELLS);
				std::memcpy(&R.m_aHShort[(Idx + size_t(w)) * size_t(H)], aHS[size_t(w)].data(), sizeof(float) * size_t(H));
				std::memcpy(&R.m_aHLong[(Idx + size_t(w)) * size_t(H)], aHL[size_t(w)].data(), sizeof(float) * size_t(H));
				for(int h = 0; h < NUM_HEADS; h++)
					R.m_aActions[(Idx + size_t(w)) * NUM_HEADS + h] = aActions[0][h];
				R.m_aLogp[Idx + size_t(w)] = Logp;
				R.m_aValue[Idx + size_t(w)] = aOutLearn[size_t(w) * size_t(Total) + size_t(Total - 1)];
				R.m_aDone[Idx + size_t(w)] = 0;

				if(Shape.m_Memory)
				{
					for(int i = 0; i < H; i++)
					{
						const float NewH = aHNewBatch[size_t(w) * size_t(H) + size_t(i)];
						aHS[size_t(w)][size_t(i)] = NewH;
						aHL[size_t(w)][size_t(i)] = Shape.m_LongDecay * aHL[size_t(w)][size_t(i)] +
									    (1.0f - Shape.m_LongDecay) * NewH;
					}
				}

				float OppLogp = 0.0f;
				SampleActions(&aOutOpp[size_t(w) * size_t(Total)], Rng, aActions[1], OppLogp);
			}

			for(int w = 0; w < W; w++)
			{
				if(!SendActions(aWorkers[size_t(w)], aActions))
				{
					std::printf("[!] воркер %d отвалился (send)\n", w);
					g_Stop = true;
					break;
				}
			}
			if(g_Stop)
				break;

			for(int w = 0; w < W; w++)
			{
				SStepReply Reply;
				if(!RecvStep(aWorkers[size_t(w)], aObs[size_t(w)], Reply))
				{
					std::printf("[!] воркер %d отвалился (recv)\n", w);
					g_Stop = true;
					break;
				}
				R.m_aReward[Idx + size_t(w)] = Reply.m_aReward[0];
				R.m_aDone[Idx + size_t(w)] = Reply.m_Done ? 1 : 0;
				TotalTicks += Reply.m_Ticks;
				Stats.m_Decisions++;
				Decisions++;

				if(Reply.m_Done)
				{
					Stats.m_Episodes++;
					Stats.m_SumLen += double(Reply.m_EpisodeTicks);
					if(Reply.m_Timeout)
						Stats.m_Timeouts++;
					else if(Reply.m_Winner == 0)
						Stats.m_Wins++;
					// новый эпизод: краткую память обнуляем, долгую оставляем
					std::fill(aHS[size_t(w)].begin(), aHS[size_t(w)].end(), 0.0f);
				}
			}
			if(g_Stop)
				break;
		}

		if(g_Stop)
			break;

		// --- GAE ---
		const float Gamma = g_Opt.m_Gamma;
		const float Lam = g_Opt.m_Lam;
		for(int w = 0; w < W; w++)
		{
			// bootstrap: ценность последнего наблюдения
			ExpandGrid(aObs[size_t(w)].m_aGrid[0], aGrid);
			SForward FB;
			Forward(Shape, P, aGrid, aObs[size_t(w)].m_aScalars[0], aHS[size_t(w)].data(), aHL[size_t(w)].data(), FB);
			float NextValue = FB.m_aOut[size_t(Shape.OutSize() - 1)];

			float Gae = 0.0f;
			for(int t = g_Opt.m_Rollout - 1; t >= 0; t--)
			{
				const size_t Idx = size_t(t) * size_t(W) + size_t(w);
				const float Value = R.m_aValue[Idx];
				const float NonTerm = R.m_aDone[Idx] ? 0.0f : 1.0f;
				const float Delta = R.m_aReward[Idx] + Gamma * NextValue * NonTerm - Value;
				Gae = Delta + Gamma * Lam * NonTerm * Gae;
				R.m_aAdv[Idx] = Gae;
				R.m_aRet[Idx] = Gae + Value;
				NextValue = Value;
			}
		}

		// нормализация преимуществ
		{
			double Sum = 0.0, SumSq = 0.0;
			const size_t N = size_t(R.m_T) * size_t(R.m_W);
			for(size_t i = 0; i < N; i++)
			{
				Sum += R.m_aAdv[i];
				SumSq += double(R.m_aAdv[i]) * R.m_aAdv[i];
			}
			const double Mean = Sum / double(N);
			const double Var = std::max(1e-8, SumSq / double(N) - Mean * Mean);
			const float Std = float(std::sqrt(Var));
			for(size_t i = 0; i < N; i++)
				R.m_aAdv[i] = float((R.m_aAdv[i] - Mean) / (Std + 1e-8));
		}

		// --- PPO update ---
		BuildOutMatrix(Shape, *pOpp, WorkOpp, g_Opt.m_UpdateThreads);
		const SUpdateStats Upd = UpdatePolicy(Shape, P, Adam, R, g_Opt, Rng, g_Opt.m_UpdateThreads, WorkLearn);
		Iteration++;

		if(!aLeague.empty() && g_Opt.m_OpponentUpdate > 0 && (Iteration % g_Opt.m_OpponentUpdate) == 0)
		{
			const size_t Slot = size_t(Iteration / g_Opt.m_OpponentUpdate) % aLeague.size();
			aLeague[Slot] = P;
		}

		// --- лог ---
		const double Now = std::chrono::duration<double>(std::chrono::steady_clock::now() - StartTime).count();
		if(g_Opt.m_PrintEvery > 0 && (Iteration % g_Opt.m_PrintEvery) == 0)
		{
			const double WindowDecisions = double(Decisions - LastLogDecisions);
			const double WindowTime = std::max(1e-6, Now - LastLogTime);
			const double TickRate = double(TotalTicks) / std::max(1e-6, Now);
			const double WinRate = Stats.m_Episodes > 0 ? double(Stats.m_Wins) / double(Stats.m_Episodes) : 0.0;
			const double AvgLen = Stats.m_Episodes > 0 ? Stats.m_SumLen / double(Stats.m_Episodes) : 0.0;
			std::printf("итер %5lld | решений %9lld | %4.0f реш/с | %5.0f тик/с (%3.0fx) | эпизодов %7lld (таймаут %6lld) | "
				    "WR %.2f | ср.длина %5.1f | vloss %.4f | H %.3f | KL %.4f | \n",
				(long long)Iteration, (long long)Decisions, WindowDecisions / WindowTime,
				TickRate, TickRate / 50.0, Stats.m_Episodes, Stats.m_Timeouts, WinRate, AvgLen,
				Upd.m_VLoss, Upd.m_Entropy, Upd.m_Kl);
			std::fflush(stdout);
			LastLogTime = Now;
			LastLogDecisions = Decisions;
			Stats.ResetWindow();
			Stats.m_SumLen = 0.0;
		}

		// --- сохранение/экспорт ---
		if(g_Opt.m_SaveEvery > 0 && (Iteration % g_Opt.m_SaveEvery) == 0)
		{
			if(SaveCheckpoint(Checkpoint.c_str(), Shape, P, Iteration, Decisions))
				std::printf("чекпоинт сохранён: %s\n", Checkpoint.c_str());
			if(ExportPolicy(g_Opt.m_ExportPath.c_str(), Shape, P))
				std::printf("политика экспортирована: %s\n", g_Opt.m_ExportPath.c_str());
		}
	}

	// --- финал ---
	if(SaveCheckpoint(Checkpoint.c_str(), Shape, P, Iteration, Decisions))
		std::printf("чекпоинт сохранён: %s\n", Checkpoint.c_str());
	if(ExportPolicy(g_Opt.m_ExportPath.c_str(), Shape, P))
		std::printf("политика экспортирована: %s\n", g_Opt.m_ExportPath.c_str());

	for(auto &Wi : aWorkers)
		KillWorker(Wi);
	std::printf("готово. итераций: %lld, решений: %lld\n", (long long)Iteration, (long long)Decisions);
	return 0;
}
