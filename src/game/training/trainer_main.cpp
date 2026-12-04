/* (c) DDNet AI Sumo Trainer.
   Отдельный исполняемый файл DDNet-Trainer.exe: поднимает обычный сервер DDNet,
   но вместо сетевого цикла крутит симуляцию максимально быстро и общается
   с Python-тренером по TCP.

   Использование:
     DDNet-Trainer.exe --map block --selftest 2000
     DDNet-Trainer.exe --map block --ipc 127.0.0.1:5555 --netport 8400
*/

#include <base/logger.h>
#include <base/os.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/antibot.h>
#include <engine/console.h>
#include <engine/engine.h>
#include <engine/http.h>
#include <engine/server.h>
#include <engine/server/databases/connection.h>
#include <engine/server/server.h>
#include <engine/shared/assertion_logger.h>
#include <engine/shared/config.h>
#include <engine/storage.h>

#include <game/server/gamecontext.h>
#include <game/training/trainer_env.h>
#include <game/training/trainer_protocol.h>
#include <game/version.h>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <thread>
#include <vector>

#if defined(CONF_FAMILY_WINDOWS)
	#include <winsock2.h>
	#include <ws2tcpip.h>
	#include <windows.h>
	typedef SOCKET TrainSocket;
	#define TRAIN_INVALID_SOCKET INVALID_SOCKET
#else
	#include <arpa/inet.h>
	#include <netdb.h>
	#include <netinet/in.h>
	#include <netinet/tcp.h>
	#include <sys/socket.h>
	#include <unistd.h>
	typedef int TrainSocket;
	#define TRAIN_INVALID_SOCKET (-1)
#endif

// Движок ссылается на эту функцию из сетевого цикла, который мы не используем.
static volatile sig_atomic_t g_Interrupted = 0;
bool IsInterrupted()
{
	return g_Interrupted != 0;
}

struct SOptions
{
	char m_aMap[64] = "block";
	char m_aIpcHost[64] = "127.0.0.1";
	int m_IpcPort = 0;
	int m_SelfTestSteps = 0;
	int m_NetPort = 0;
	int m_Seed = 1;
	bool m_Verbose = false;
	bool m_DumpObs = false;
	bool m_Smoke = false;
	bool m_OutcomeOnly = false;
	bool m_TimePenaltySet = false;
	float m_TimePenalty = 0.0005f;
	bool m_HookRewardSet = false;
	float m_HookReward = 0.0015f;
	bool m_TimeoutPenaltySet = false;
	float m_TimeoutPenalty = 1.5f;
	char m_aRewardsFile[512] = "";
	Trainer::SConfig m_Env;
};

static SOptions g_Options;

// ---------------------------------------------------------------------------------------------
// Параметры командной строки
// ---------------------------------------------------------------------------------------------
static void PrintUsage()
{
	printf("DDNet-Trainer — обучение ИИ-сумо (1 мозг на 2 ти)\n");
	printf("Параметры:\n");
	printf("  --map NAME            карта (sv_map), например block\n");
	printf("  --ipc HOST:PORT       адрес Python-тренера (TCP)\n");
	printf("  --selftest [N]        прогон случайной политики, N шагов (по умолчанию 2000)\n");
	printf("  --frameskip N         тиков симуляции на одно решение (по умолчанию 2)\n");
	printf("  --max-ticks N         максимум тиков эпизода (по умолчанию 500)\n");
	printf("  --shaping F           вспомогательная награда, 0 = только победа (по умолчанию 1)\n");
	printf("  --outcome-only        только исходы: победа/поражение/таймаут/ничья,\n");
	printf("                        без наград за удары, хук, сближение и штрафов за время/нажатия\n");
	printf("  --time-penalty F      штраф за каждый тик (по умолчанию 0.0005; действует и с --outcome-only)\n");
	printf("  --hook-reward F       награда за тик, пока крюк держит противника (действует и с --outcome-only)\n");
	printf("  --timeout-penalty F   штраф обоим за таймаут (по умолчанию 1.5)\n");
	printf("  --rewards-file PATH   txt с наградами (ключ=значение); перекрывает флаги выше\n");
	printf("  --random-spawn 0|1    рандомизация точек спавна (по умолчанию 1)\n");
	printf("  --seed N              зерно ГПСЧ\n");
	printf("  --netport N           UDP-порт сервера (по умолчанию 0 — авто)\n");
	printf("  --verbose             печатать итог каждого эпизода\n");
	printf("  --dump-obs            вывести наблюдение первого шага и выйти\n");
	printf("  --smoke               дым-тест: проверить, что ввод двигает обоих ти\n");
}

static void LoadRewardsFile(const char *pPath)
{
	std::ifstream File(pPath);
	if(!File)
	{
		printf("не удалось открыть файл наград '%s'\n", pPath);
		return;
	}

	auto Trim = [](std::string &S) {
		const size_t A = S.find_first_not_of(" \t\r\n");
		const size_t B = S.find_last_not_of(" \t\r\n");
		S = A == std::string::npos ? std::string() : S.substr(A, B - A + 1);
	};

	std::string Line;
	int Loaded = 0;
	while(std::getline(File, Line))
	{
		const size_t Start = Line.find_first_not_of(" \t\r\n");
		if(Start == std::string::npos || Line[Start] == '#' || Line[Start] == ';')
			continue;
		const size_t Eq = Line.find('=', Start);
		if(Eq == std::string::npos)
			continue;

		std::string Key = Line.substr(Start, Eq - Start);
		std::string Value = Line.substr(Eq + 1);
		Trim(Key);
		Trim(Value);
		// Всё после # или ; — комментарий на русском, его не парсим.
		const size_t Comment = Value.find_first_of("#;");
		if(Comment != std::string::npos)
			Value = Value.substr(0, Comment);
		Trim(Value);
		if(Key.empty() || Value.empty())
			continue;

		Trainer::SConfig &Env = g_Options.m_Env;
		const float FloatValue = str_tofloat(Value.c_str());
		const int IntValue = str_toint(Value.c_str());
		if(Key == "win_reward")
			Env.m_WinReward = FloatValue;
		else if(Key == "lose_penalty")
			Env.m_LosePenalty = FloatValue;
		else if(Key == "timeout_penalty")
			Env.m_TimeoutPenalty = FloatValue;
		else if(Key == "kill_bonus")
			Env.m_KillBonus = FloatValue;
		else if(Key == "shaping")
			Env.m_Shaping = FloatValue;
		else if(Key == "hit_reward")
			Env.m_HitReward = FloatValue;
		else if(Key == "max_hit_rewards")
			Env.m_MaxHitRewards = std::max(0, IntValue);
		else if(Key == "hook_reward")
			Env.m_HookReward = FloatValue;
		else if(Key == "time_penalty")
			Env.m_TimePenalty = FloatValue;
		else if(Key == "overcommit_reward")
			Env.m_OvercommitReward = FloatValue;
		else if(Key == "action_cost")
			Env.m_ActionCost = FloatValue;
		else if(Key == "hook_miss_penalty")
			Env.m_HookMissPenalty = FloatValue;
		else if(Key == "fire_miss_penalty")
			Env.m_FireMissPenalty = FloatValue;
		else if(Key == "danger_weight")
			Env.m_DangerWeight = FloatValue;
		else if(Key == "freeze_grace_ticks")
			Env.m_FreezeGraceTicks = std::max(0, IntValue);
		else if(Key == "draw_penalty")
			continue; // считается в train.py
		else
		{
			printf("неизвестная награда в файле: '%s'\n", Key.c_str());
			continue;
		}
		Loaded++;
	}
	printf("награды загружены из '%s' (%d параметров)\n", pPath, Loaded);
}

static bool ParseArgs(int argc, const char **argv)
{
	for(int i = 1; i < argc; i++)
	{
		const char *pArg = argv[i];
		auto Next = [&](const char *pDefault) -> const char * {
			if(i + 1 < argc)
				return argv[++i];
			return pDefault;
		};

		if(str_comp(pArg, "--help") == 0 || str_comp(pArg, "-h") == 0)
		{
			PrintUsage();
			return false;
		}
		else if(str_comp(pArg, "--map") == 0)
		{
			str_copy(g_Options.m_aMap, Next(g_Options.m_aMap), sizeof(g_Options.m_aMap));
		}
		else if(str_comp(pArg, "--ipc") == 0)
		{
			const char *pAddr = Next(nullptr);
			if(pAddr != nullptr)
			{
				const char *pColon = str_find(pAddr, ":");
				if(pColon != nullptr)
				{
					str_copy(g_Options.m_aIpcHost, pAddr, std::min(size_t(pColon - pAddr) + 1, sizeof(g_Options.m_aIpcHost)));
					g_Options.m_IpcPort = str_toint(pColon + 1);
				}
			}
		}
		else if(str_comp(pArg, "--selftest") == 0)
		{
			g_Options.m_SelfTestSteps = 2000;
			if(i + 1 < argc && argv[i + 1][0] != '-')
				g_Options.m_SelfTestSteps = str_toint(argv[++i]);
		}
		else if(str_comp(pArg, "--frameskip") == 0)
		{
			g_Options.m_Env.m_FrameSkip = str_toint(Next("2"));
		}
		else if(str_comp(pArg, "--max-ticks") == 0)
		{
			g_Options.m_Env.m_MaxEpisodeTicks = str_toint(Next("500"));
		}
		else if(str_comp(pArg, "--shaping") == 0)
		{
			g_Options.m_Env.m_Shaping = str_tofloat(Next("1"));
		}
		else if(str_comp(pArg, "--random-spawn") == 0)
		{
			g_Options.m_Env.m_RandomSpawn = str_toint(Next("1")) != 0;
		}
		else if(str_comp(pArg, "--seed") == 0)
		{
			g_Options.m_Seed = str_toint(Next("1"));
			g_Options.m_Env.m_Seed = unsigned(g_Options.m_Seed);
		}
		else if(str_comp(pArg, "--netport") == 0)
		{
			g_Options.m_NetPort = str_toint(Next("0"));
		}
		else if(str_comp(pArg, "--verbose") == 0)
		{
			g_Options.m_Verbose = true;
		}
		else if(str_comp(pArg, "--dump-obs") == 0)
		{
			g_Options.m_DumpObs = true;
		}
		else if(str_comp(pArg, "--smoke") == 0)
		{
			g_Options.m_Smoke = true;
		}
		else if(str_comp(pArg, "--outcome-only") == 0)
		{
			g_Options.m_OutcomeOnly = true;
		}
		else if(str_comp(pArg, "--time-penalty") == 0)
		{
			g_Options.m_TimePenalty = str_tofloat(Next("0.0005"));
			g_Options.m_TimePenaltySet = true;
		}
		else if(str_comp(pArg, "--hook-reward") == 0)
		{
			g_Options.m_HookReward = str_tofloat(Next("0.0015"));
			g_Options.m_HookRewardSet = true;
		}
		else if(str_comp(pArg, "--timeout-penalty") == 0)
		{
			g_Options.m_TimeoutPenalty = str_tofloat(Next("1.5"));
			g_Options.m_TimeoutPenaltySet = true;
		}
		else if(str_comp(pArg, "--rewards-file") == 0)
		{
			str_copy(g_Options.m_aRewardsFile, Next(""), sizeof(g_Options.m_aRewardsFile));
		}
		else
		{
			log_warn("trainer", "неизвестный параметр: %s", pArg);
		}
	}

	// «Только исходы»: убираем все подсказки о стиле. Остаются терминальные
	// награды (победа/поражение/таймаут) и штраф за ничью, который считается
	// в Python-тренере. Применяем после разбора, чтобы флаг не зависел от
	// порядка аргументов.
	if(g_Options.m_OutcomeOnly)
	{
		g_Options.m_Env.m_Shaping = 0.0f;
		g_Options.m_Env.m_HitReward = 0.0f;
		g_Options.m_Env.m_DangerWeight = 0.0f;
		g_Options.m_Env.m_HookReward = 0.0f;
		g_Options.m_Env.m_TimePenalty = 0.0f;
		g_Options.m_Env.m_KillBonus = 0.0f;
		g_Options.m_Env.m_OvercommitReward = 0.0f;
		g_Options.m_Env.m_ActionCost = 0.0f;
	}
	// Явно заданный штраф за время применяем после --outcome-only, чтобы
	// флаг работал в любом порядке аргументов.
	if(g_Options.m_TimePenaltySet)
		g_Options.m_Env.m_TimePenalty = g_Options.m_TimePenalty;
	// Крюк: даже в режиме «только исходы» можно оставить маленькую награду
	// за удержание противника, иначе политика часто вырождается в «стоять и бить».
	if(g_Options.m_HookRewardSet)
		g_Options.m_Env.m_HookReward = g_Options.m_HookReward;
	if(g_Options.m_TimeoutPenaltySet)
		g_Options.m_Env.m_TimeoutPenalty = g_Options.m_TimeoutPenalty;
	if(g_Options.m_aRewardsFile[0] != '\0')
		LoadRewardsFile(g_Options.m_aRewardsFile);
	return true;
}

// ---------------------------------------------------------------------------------------------
// Конфигурация сервера под обучение
// ---------------------------------------------------------------------------------------------
static void ApplyTrainerConfig()
{
	str_copy(g_Config.m_SvName, "AI Sumo Trainer");
	str_copy(g_Config.m_SvMap, g_Options.m_aMap);
	str_copy(g_Config.m_SvGametype, "mod");
	str_copy(g_Config.m_Bindaddr, "127.0.0.1");
	str_copy(g_Config.m_SvRegister, "0");

	g_Config.m_SvPort = g_Options.m_NetPort;
	g_Config.m_SvMaxClients = 2;
	g_Config.m_SvRegisterPort = 0;
	g_Config.m_EcPort = 0;
	g_Config.m_SvWarmup = 0;
	g_Config.m_SvHit = 1;
	g_Config.m_SvTeam = 0;
	g_Config.m_SvFreezeDelay = 3;
	g_Config.m_SvPracticeByDefault = 0;
	g_Config.m_SvTestingCommands = 0;
	g_Config.m_SvMaxAfkTime = 0;
	g_Config.m_SvTeeHistorian = 0;
	g_Config.m_SvUseSql = 0;
	g_Config.m_SvSqliteFile[0] = '\0';
	g_Config.m_SvDDRaceTuneReset = 0;
	g_Config.m_SvEndlessDrag = 0;
	g_Config.m_SvDeepfly = 1;
	g_Config.m_SvNoWeakHook = 0;
	g_Config.m_SvRescue = 0;
	g_Config.m_SvShowOthersDefault = 0;
}

// ---------------------------------------------------------------------------------------------
// TCP-клиент до Python-тренера
// ---------------------------------------------------------------------------------------------
static TrainSocket ConnectToIpc(const char *pHost, int Port)
{
#if defined(CONF_FAMILY_WINDOWS)
	WSADATA WsaData;
	if(WSAStartup(MAKEWORD(2, 2), &WsaData) != 0)
		return TRAIN_INVALID_SOCKET;
#endif
	struct addrinfo Hints;
	mem_zero(&Hints, sizeof(Hints));
	Hints.ai_family = AF_INET;
	Hints.ai_socktype = SOCK_STREAM;

	char aPort[16];
	str_format(aPort, sizeof(aPort), "%d", Port);

	struct addrinfo *pResult = nullptr;
	if(getaddrinfo(pHost, aPort, &Hints, &pResult) != 0)
		return TRAIN_INVALID_SOCKET;

	TrainSocket Sock = socket(pResult->ai_family, pResult->ai_socktype, pResult->ai_protocol);
	if(Sock == TRAIN_INVALID_SOCKET)
	{
		freeaddrinfo(pResult);
		return TRAIN_INVALID_SOCKET;
	}

	if(connect(Sock, pResult->ai_addr, int(pResult->ai_addrlen)) != 0)
	{
#if defined(CONF_FAMILY_WINDOWS)
		closesocket(Sock);
#else
		close(Sock);
#endif
		freeaddrinfo(pResult);
		return TRAIN_INVALID_SOCKET;
	}

	// Без этого маленькие сообщения «склеиваются» алгоритмом Нейгла,
	// и шаг обучения начинает стоить лишние миллисекунды.
	int NoDelay = 1;
	setsockopt(Sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&NoDelay), sizeof(NoDelay));
	freeaddrinfo(pResult);
	return Sock;
}

static void CloseSocket(TrainSocket Sock)
{
	if(Sock == TRAIN_INVALID_SOCKET)
		return;
#if defined(CONF_FAMILY_WINDOWS)
	closesocket(Sock);
#else
	close(Sock);
#endif
}

static bool SendAll(TrainSocket Sock, const void *pData, int Size)
{
	const char *pPos = static_cast<const char *>(pData);
	while(Size > 0)
	{
		const int Sent = send(Sock, pPos, Size, 0);
		if(Sent <= 0)
			return false;
		pPos += Sent;
		Size -= Sent;
	}
	return true;
}

static bool RecvAll(TrainSocket Sock, void *pData, int Size)
{
	char *pPos = static_cast<char *>(pData);
	while(Size > 0)
	{
		const int Received = recv(Sock, pPos, Size, 0);
		if(Received <= 0)
			return false;
		pPos += Received;
		Size -= Received;
	}
	return true;
}

// ---------------------------------------------------------------------------------------------
// Заполнение буфера шага
// ---------------------------------------------------------------------------------------------
static void AppendInt(std::vector<char> &Buffer, int Value)
{
	const char *p = reinterpret_cast<const char *>(&Value);
	Buffer.insert(Buffer.end(), p, p + sizeof(Value));
}

static void AppendFloat(std::vector<char> &Buffer, float Value)
{
	const char *p = reinterpret_cast<const char *>(&Value);
	Buffer.insert(Buffer.end(), p, p + sizeof(Value));
}

static void AppendBytes(std::vector<char> &Buffer, const void *pData, int Size)
{
	const char *p = static_cast<const char *>(pData);
	Buffer.insert(Buffer.end(), p, p + Size);
}

static bool SendStepMessage(TrainSocket Sock, const Trainer::CTrainerEnv &Env, const Trainer::SStepInfo &Info)
{
	std::vector<char> Message;
	Message.reserve(1400);

	Trainer::SMsgHeader Header;
	Header.m_Magic = Trainer::PROTOCOL_MAGIC;
	Header.m_Type = Trainer::MSG_STEP;
	Header.m_Size = 0; // заполним ниже, после payload
	AppendBytes(Message, &Header, sizeof(Header));

	std::vector<char> &Payload = Message;
	AppendInt(Payload, Info.m_Done ? 1 : 0);
	AppendInt(Payload, Info.m_Timeout ? 1 : 0);
	AppendInt(Payload, Info.m_Winner);
	AppendInt(Payload, Info.m_EpisodeTicks);
	AppendInt(Payload, Info.m_EpisodeIndex);
	AppendInt(Payload, Info.m_Ticks);
	AppendFloat(Payload, Info.m_aReward[0]);
	AppendFloat(Payload, Info.m_aReward[1]);

	for(int i = 0; i < Trainer::NUM_AGENTS; i++)
	{
		const Trainer::SObservation &Obs = Env.Observation(i);
		AppendBytes(Payload, Obs.m_aScalars, sizeof(Obs.m_aScalars));
		AppendBytes(Payload, Obs.m_aGrid, sizeof(Obs.m_aGrid));
	}

	// Одно сообщение = один TCP-пакет (иначе Nagle добавляет миллисекунды).
	Trainer::SMsgHeader *pHeader = reinterpret_cast<Trainer::SMsgHeader *>(Message.data());
	pHeader->m_Size = int(Message.size() - sizeof(Trainer::SMsgHeader));

	return SendAll(Sock, Message.data(), int(Message.size()));
}

static bool SendHello(TrainSocket Sock, const Trainer::CTrainerEnv &Env)
{
	Trainer::SHello Hello;
	mem_zero(&Hello, sizeof(Hello));
	Hello.m_Version = Trainer::PROTOCOL_VERSION;
	Hello.m_NumAgents = Trainer::NUM_AGENTS;
	Hello.m_NumHeads = Trainer::NUM_ACTION_HEADS;
	for(int i = 0; i < Trainer::NUM_ACTION_HEADS; i++)
		Hello.m_aHeadSizes[i] = Trainer::g_aActionSizes[i];
	Hello.m_NumScalars = Trainer::NUM_SCALARS;
	Hello.m_GridCells = Trainer::GRID_CELLS;
	Hello.m_FrameSkip = Env.Config().m_FrameSkip;
	Hello.m_MaxEpisodeTicks = Env.Config().m_MaxEpisodeTicks;
	str_copy(Hello.m_aMapName, Env.MapName(), sizeof(Hello.m_aMapName));

	std::vector<char> Message;
	Message.reserve(sizeof(Trainer::SMsgHeader) + sizeof(Hello));
	Trainer::SMsgHeader Header;
	Header.m_Magic = Trainer::PROTOCOL_MAGIC;
	Header.m_Type = Trainer::MSG_HELLO;
	Header.m_Size = sizeof(Hello);
	AppendBytes(Message, &Header, sizeof(Header));
	AppendBytes(Message, &Hello, sizeof(Hello));

	return SendAll(Sock, Message.data(), int(Message.size()));
}

// ---------------------------------------------------------------------------------------------
// Режим самопроверки (без Python): случайная политика, замер скорости.
// ---------------------------------------------------------------------------------------------
static int RunSelfTest(Trainer::CTrainerEnv &Env, int Steps)
{
	std::mt19937 Rng(g_Options.m_Seed);
	int aActions[Trainer::NUM_AGENTS][Trainer::NUM_ACTION_HEADS];

	int Episodes = 0;
	int aWins[Trainer::NUM_AGENTS] = {0, 0};
	int Timeouts = 0;
	long long Ticks = 0;
	int LongestEpisode = 0;
	int aHits[Trainer::NUM_AGENTS] = {0, 0};

	const int64_t Start = time_get();
	for(int Step = 0; Step < Steps; Step++)
	{
		for(int i = 0; i < Trainer::NUM_AGENTS; i++)
			for(int h = 0; h < Trainer::NUM_ACTION_HEADS; h++)
				aActions[i][h] = int(Rng() % unsigned(Trainer::g_aActionSizes[h]));

		Trainer::SStepInfo Info;
		Env.Step(aActions, &Info);
		Ticks += Info.m_Ticks;
		for(int i = 0; i < Trainer::NUM_AGENTS; i++)
			aHits[i] += Info.m_aHits[i];

		if(Info.m_Done)
		{
			Episodes++;
			LongestEpisode = std::max(LongestEpisode, Info.m_EpisodeTicks);
			if(Info.m_Timeout)
				Timeouts++;
			else if(Info.m_Winner >= 0)
				aWins[Info.m_Winner]++;
		}
	}

	const float Seconds = (time_get() - Start) / float(time_freq());
	printf("\n=== самопроверка ===\n");
	printf("шагов: %d, тиков: %lld, эпизодов: %d\n", Steps, Ticks, Episodes);
	printf("время: %.2f c, шагов/с: %.0f, тиков/с: %.0f, ускорение: %.0fx\n",
		Seconds, Steps / std::max(Seconds, 0.0001f), Ticks / std::max(Seconds, 0.0001f), Ticks / std::max(Seconds, 0.0001f) / 50.0f);
	printf("побед агента 0: %d, агента 1: %d, таймаутов: %d\n", aWins[0], aWins[1], Timeouts);
	printf("попаданий по противнику: агент 0 = %d, агент 1 = %d\n", aHits[0], aHits[1]);
	printf("самый длинный эпизод: %d тиков\n", LongestEpisode);
	printf("карта: %s\n", Env.MapName());
	return 0;
}

// ---------------------------------------------------------------------------------------------
// Основной цикл обучения по протоколу
// ---------------------------------------------------------------------------------------------
static int RunIpc(Trainer::CTrainerEnv &Env)
{
	TrainSocket Sock = TRAIN_INVALID_SOCKET;
	for(int Attempt = 0; Attempt < 120 && Sock == TRAIN_INVALID_SOCKET; Attempt++)
	{
		Sock = ConnectToIpc(g_Options.m_aIpcHost, g_Options.m_IpcPort);
		if(Sock == TRAIN_INVALID_SOCKET)
			std::this_thread::sleep_for(std::chrono::milliseconds(250));
	}
	if(Sock == TRAIN_INVALID_SOCKET)
	{
		log_error("trainer", "не удалось подключиться к Python-тренеру %s:%d", g_Options.m_aIpcHost, g_Options.m_IpcPort);
		return 1;
	}
	log_info("trainer", "подключились к тренеру %s:%d", g_Options.m_aIpcHost, g_Options.m_IpcPort);

	if(!SendHello(Sock, Env))
	{
		CloseSocket(Sock);
		return 1;
	}

	int Episodes = 0;
	long long TotalTicks = 0;
	int aWins[Trainer::NUM_AGENTS] = {0, 0};
	int Timeouts = 0;
	const int64_t Start = time_get();

	while(!IsInterrupted())
	{
		Trainer::SMsgHeader Header;
		if(!RecvAll(Sock, &Header, sizeof(Header)))
			break;
		if(Header.m_Magic != Trainer::PROTOCOL_MAGIC)
		{
			log_error("trainer", "неверный протокол (magic=0x%08X)", Header.m_Magic);
			break;
		}
		if(Header.m_Type == Trainer::MSG_QUIT)
			break;
		if(Header.m_Type == Trainer::MSG_ACTIONS)
		{
			if(Header.m_Size != int(sizeof(int) * Trainer::NUM_AGENTS * Trainer::NUM_ACTION_HEADS))
			{
				log_error("trainer", "неверный размер сообщения ACTIONS: %d", Header.m_Size);
				break;
			}
			int aActions[Trainer::NUM_AGENTS][Trainer::NUM_ACTION_HEADS];
			if(!RecvAll(Sock, aActions, sizeof(aActions)))
				break;

			Trainer::SStepInfo Info;
			Env.Step(aActions, &Info);
			TotalTicks += Info.m_Ticks;

			if(Info.m_Done)
			{
				Episodes++;
				if(Info.m_Timeout)
					Timeouts++;
				else if(Info.m_Winner >= 0)
					aWins[Info.m_Winner]++;

				if(g_Options.m_Verbose)
				{
					printf("эпизод %d: победитель %d, тиков %d, таймаут %d\n",
						Info.m_EpisodeIndex, Info.m_Winner, Info.m_EpisodeTicks, Info.m_Timeout ? 1 : 0);
					fflush(stdout);
				}
			}

			if(!SendStepMessage(Sock, Env, Info))
				break;
		}
		else if(Header.m_Type == Trainer::MSG_RESET)
		{
			Env.Reset();
			Trainer::SStepInfo Info;
			Info.m_EpisodeTicks = 0;
			Info.m_EpisodeIndex = Env.EpisodeIndex();
			if(!SendStepMessage(Sock, Env, Info))
				break;
		}
		else
		{
			log_warn("trainer", "неизвестный тип сообщения: %d", Header.m_Type);
			break;
		}
	}

	const float Seconds = (time_get() - Start) / float(time_freq());
	printf("\n=== итог ===\n");
	printf("эпизодов: %d, тиков: %lld, тиков/с: %.0f (%.0fx реального времени)\n",
		Episodes, TotalTicks, TotalTicks / std::max(Seconds, 0.0001f), TotalTicks / std::max(Seconds, 0.0001f) / 50.0f);
	printf("побед агента 0: %d, агента 1: %d, таймаутов: %d\n", aWins[0], aWins[1], Timeouts);
	fflush(stdout);

	CloseSocket(Sock);
	return 0;
}

// ---------------------------------------------------------------------------------------------
// Отладка: печать наблюдения и дым-тест управления
// ---------------------------------------------------------------------------------------------
static void DumpObservation(const Trainer::CTrainerEnv &Env)
{
	printf("карта: %s\n", Env.MapName());
	for(int i = 0; i < Trainer::NUM_AGENTS; i++)
	{
		const Trainer::SObservation &Obs = Env.Observation(i);
		printf("\n--- агент %d ---\n", i);
		printf("позиция=(%.0f, %.0f) скорость=(%.0f, %.0f) жив=%.0f опасность=%.2f дистанция=%.0f\n",
			Obs.m_aScalars[Trainer::SCALAR_SELF_X] * 1000.0f,
			Obs.m_aScalars[Trainer::SCALAR_SELF_Y] * 1000.0f,
			Obs.m_aScalars[Trainer::SCALAR_VEL_X] * 1000.0f,
			Obs.m_aScalars[Trainer::SCALAR_VEL_Y] * 1000.0f,
			Obs.m_aScalars[Trainer::SCALAR_ALIVE],
			Obs.m_aScalars[Trainer::SCALAR_HAZARD_DIST_SELF],
			Obs.m_aScalars[Trainer::SCALAR_DIST] * 512.0f);

		printf("скаляры:\n ");
		for(int s = 0; s < Trainer::NUM_SCALARS; s++)
		{
			printf(" %6.3f", Obs.m_aScalars[s]);
			if((s + 1) % 9 == 0)
				printf("\n ");
		}
		printf("\nсетка 15x15 (S=я, O=противник, #=твёрдое, N=без крюка, F=фриз, D=глубокий фриз, X=смерть, u=разфриз):\n");
		for(int gy = 0; gy < Trainer::GRID_SIZE; gy++)
		{
			for(int gx = 0; gx < Trainer::GRID_SIZE; gx++)
			{
				const unsigned char Bits = Obs.m_aGrid[gy * Trainer::GRID_SIZE + gx];
				char c = '.';
				if(Bits & Trainer::GRIDBIT_SOLID)
					c = '#';
				if(Bits & Trainer::GRIDBIT_NOHOOK)
					c = 'N';
				if(Bits & Trainer::GRIDBIT_DEATH)
					c = 'X';
				if(Bits & Trainer::GRIDBIT_FREEZE)
					c = 'F';
				if(Bits & Trainer::GRIDBIT_DEEP_FREEZE)
					c = 'D';
				if(Bits & Trainer::GRIDBIT_LIVE_FREEZE)
					c = 'L';
				if(Bits & Trainer::GRIDBIT_UNFREEZE)
					c = 'u';
				if(gx == Trainer::GRID_RADIUS && gy == Trainer::GRID_RADIUS)
					c = 'S';
				if(Bits & Trainer::GRIDBIT_OPPONENT)
					c = 'O';
				putchar(c);
			}
			putchar('\n');
		}
	}
}

static int RunSmoke(Trainer::CTrainerEnv &Env)
{
	int aActions[Trainer::NUM_AGENTS][Trainer::NUM_ACTION_HEADS] = {};
	printf("дым-тест: агент 0 должен идти вправо, агент 1 — влево\n");
	for(int Step = 0; Step < 40; Step++)
	{
		aActions[0][Trainer::ACTION_MOVE] = 2;
		aActions[1][Trainer::ACTION_MOVE] = 1;
		aActions[0][Trainer::ACTION_JUMP] = (Step % 8 == 0) ? 1 : 0;
		aActions[1][Trainer::ACTION_JUMP] = (Step % 8 == 4) ? 1 : 0;

		Trainer::SStepInfo Info;
		Env.Step(aActions, &Info);

		if(Step % 4 == 0 || Info.m_Done)
		{
			const Trainer::SObservation &O0 = Env.Observation(0);
			const Trainer::SObservation &O1 = Env.Observation(1);
			printf("шаг %2d: A0=(%6.0f,%6.0f) A1=(%6.0f,%6.0f) дистанция %5.0f%s\n",
				Step,
				O0.m_aScalars[Trainer::SCALAR_SELF_X] * 1000.0f,
				O0.m_aScalars[Trainer::SCALAR_SELF_Y] * 1000.0f,
				O1.m_aScalars[Trainer::SCALAR_SELF_X] * 1000.0f,
				O1.m_aScalars[Trainer::SCALAR_SELF_Y] * 1000.0f,
				O0.m_aScalars[Trainer::SCALAR_DIST] * 512.0f,
				Info.m_Done ? "  <-- эпизод завершён" : "");
		}
	}
	return 0;
}

// ---------------------------------------------------------------------------------------------
// Интерактивный мастер: запуск без параметров спрашивает карту/время/воркеры
// и стартует Python-тренер.
// ---------------------------------------------------------------------------------------------
#if defined(CONF_FAMILY_WINDOWS)
static std::string WideToUtf8(const std::wstring &Text)
{
	if(Text.empty())
		return {};
	const int Size = WideCharToMultiByte(CP_UTF8, 0, Text.c_str(), int(Text.size()), nullptr, 0, nullptr, nullptr);
	std::string Result(size_t(Size), '\0');
	WideCharToMultiByte(CP_UTF8, 0, Text.c_str(), int(Text.size()), Result.data(), Size, nullptr, nullptr);
	return Result;
}

static std::wstring Utf8ToWide(const std::string &Text)
{
	if(Text.empty())
		return {};
	const int Size = MultiByteToWideChar(CP_UTF8, 0, Text.c_str(), int(Text.size()), nullptr, 0);
	std::wstring Result(size_t(Size), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, Text.c_str(), int(Text.size()), Result.data(), Size);
	return Result;
}

static std::wstring GetExePathW()
{
	wchar_t aBuf[MAX_PATH * 4];
	const DWORD Len = GetModuleFileNameW(nullptr, aBuf, DWORD(std::size(aBuf)));
	if(Len == 0)
		return L"";
	return std::wstring(aBuf, Len);
}

static int SpawnAndWaitW(const std::wstring &CommandLine)
{
	STARTUPINFOW Si;
	ZeroMemory(&Si, sizeof(Si));
	Si.cb = sizeof(Si);
	PROCESS_INFORMATION Pi;
	ZeroMemory(&Pi, sizeof(Pi));

	std::vector<wchar_t> Buffer(CommandLine.begin(), CommandLine.end());
	Buffer.push_back(0);

	if(!CreateProcessW(nullptr, Buffer.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &Si, &Pi))
	{
		printf("[!] Не удалось запустить Python (код ошибки %lu)\n", GetLastError());
		return 1;
	}
	WaitForSingleObject(Pi.hProcess, INFINITE);
	DWORD ExitCode = 0;
	GetExitCodeProcess(Pi.hProcess, &ExitCode);
	CloseHandle(Pi.hProcess);
	CloseHandle(Pi.hThread);
	return int(ExitCode);
}
#endif

static int AskInt(const char *pPrompt, int Default, int Min, int Max)
{
	printf("%s [%d]: ", pPrompt, Default);
	fflush(stdout);
	std::string Line;
	if(!std::getline(std::cin, Line) || Line.empty())
		return Default;
	const int Value = atoi(Line.c_str());
	if(Value < Min || Value > Max)
		return Default;
	return Value;
}

static int RunWizard()
{
#if !defined(CONF_FAMILY_WINDOWS)
	printf("Интерактивный мастер доступен только на Windows.\n");
	printf("Запустите: py -3.14 ai_sumo/train.py --map <карта> --minutes 10\n");
	return 1;
#else
	SetConsoleOutputCP(CP_UTF8);

	const std::wstring ExePath = GetExePathW();
	const size_t Slash = ExePath.find_last_of(L"\\/");
	if(Slash == std::wstring::npos)
		return 1;
	const std::wstring ExeDir = ExePath.substr(0, Slash);
	const std::wstring RepoDir = ExeDir + L"\\..";

	printf("\n====================================================\n");
	printf("  DDNet AI Sumo — обучение (1 мозг управляет 2 ти)\n");
	printf("====================================================\n\n");

	// Список карт рядом с exe: data/maps/*.map
	std::vector<std::wstring> vMaps;
	std::error_code Ec;
	const std::wstring MapDir = ExeDir + L"\\data\\maps";
	for(const auto &Entry : std::filesystem::directory_iterator(MapDir, Ec))
	{
		if(!Entry.is_regular_file(Ec))
			continue;
		if(Entry.path().extension() != L".map")
			continue;
		vMaps.push_back(Entry.path().stem().wstring());
	}
	std::sort(vMaps.begin(), vMaps.end(), [](const std::wstring &A, const std::wstring &B) {
		return _wcsicmp(A.c_str(), B.c_str()) < 0;
	});
	vMaps.erase(std::unique(vMaps.begin(), vMaps.end()), vMaps.end());

	if(vMaps.empty())
	{
		printf("[!] В %s нет .map файлов.\n", WideToUtf8(MapDir).c_str());
		printf("    Скопируйте карту в эту папку и запустите exe снова.\n");
		return 1;
	}

	printf("Доступные карты:\n");
	const size_t MaxShow = std::min<size_t>(vMaps.size(), 25);
	for(size_t i = 0; i < MaxShow; i++)
		printf("  %2zu) %s\n", i + 1, WideToUtf8(vMaps[i]).c_str());
	if(vMaps.size() > MaxShow)
		printf("  ... и ещё %zu\n", vMaps.size() - MaxShow);
	printf("\n");

	const int MapIndex = AskInt("Номер карты", 1, 1, int(vMaps.size()));
	const std::wstring MapName = vMaps[size_t(MapIndex - 1)];

	const int Minutes = AskInt("Сколько минут обучать (0 = бесконечно)", 10, 0, 1000000);
	const int Workers = AskInt("Сколько процессов-симуляций (1-16)", 12, 1, 16);
	const int Shaping = AskInt("Вспомогательная награда: 1=да, 0=строго победа", 1, 0, 1);
	const int Memory = AskInt("Память (GRU): 1=да, 0=нет", 0, 0, 1);
	const int Fresh = AskInt("Начать с нуля: 1=да (стереть прогресс), 0=продолжить с чекпоинта", 0, 0, 1);

	const std::wstring ScriptPath = RepoDir + L"\\ai_sumo\\train.py";
	if(!std::filesystem::exists(ScriptPath, Ec))
	{
		printf("\n[!] Не найден %s\n", WideToUtf8(ScriptPath).c_str());
		printf("    Запустите exe из папки build-release (или build) внутри репозитория DDNet.\n");
		return 1;
	}

	// Ищем Python: сначала лаунчер py (с версией 3.14), затем python.exe.
	std::wstring PythonExe = L"py";
	std::wstring PythonArgs = L" -3.14";
	wchar_t aFound[MAX_PATH];
	if(SearchPathW(nullptr, L"py.exe", nullptr, MAX_PATH, aFound, nullptr) == 0)
	{
		PythonExe = L"python";
		PythonArgs = L"";
	}

	std::wstring Command = L"\"" + PythonExe + L"\"" + PythonArgs + L" \"" + ScriptPath + L"\"" +
			       L" --map \"" + MapName + L"\"" +
			       L" --workers " + std::to_wstring(Workers) +
			       L" --minutes " + std::to_wstring(Minutes) +
			       L" --shaping " + std::to_wstring(Shaping) +
			       L" --memory " + std::to_wstring(Memory > 0 ? 2 : 0) +
			       L" --opponent ghost --ghost-mix 0.9 --opponent-update 1 --league-size 1"
			       L" --update-threads 8 --epochs 3" +
			       (Fresh ? L" --fresh" : L"");

	printf("\n----------------------------------------------------\n");
	printf("карта:    %s\n", WideToUtf8(MapName).c_str());
			if(Minutes > 0)
		printf("время:    %d мин\n", Minutes);
	else
		printf("время:    без ограничения (остановка — любая клавиша)\n");
	printf("воркеров: %d\n", Workers);
	printf("награда:  %s\n", Shaping ? "победа + вспомогательная" : "строго победа (+1/0)");
	printf("память:   %s\n", Memory ? "GRU + характер соперника" : "нет");
	printf("старт:    %s\n", Fresh ? "с нуля" : "продолжение с чекпоинта");
	printf("----------------------------------------------------\n\n");
	printf("Запуск обучения...\n\n");
	fflush(stdout);

	const int Ret = SpawnAndWaitW(Command);

	printf("\n====================================================\n");
	if(Ret == 0)
		printf("  Обучение завершено.\n");
	else
		printf("  Тренер завершился с кодом %d.\n", Ret);
	printf("  Чекпоинт: ai_sumo\\checkpoints\\ppo_sumo.pt\n");
	printf("  Запустите exe снова, чтобы продолжить обучение.\n");
	printf("====================================================\n");
	printf("\nНажмите Enter для выхода...");
	fflush(stdout);
	std::string Line;
	std::getline(std::cin, Line);
	return Ret;
#endif
}

// ---------------------------------------------------------------------------------------------
// Точка входа, которую вызывает CServer::Run() после загрузки карты и OnInit.
// ---------------------------------------------------------------------------------------------
static int TrainingEntry(CServer *pServer)
{
	if(pServer->ErrorShutdown())
	{
		log_error("trainer", "инициализация сервера завершилась ошибкой");
		return 1;
	}

	Trainer::CTrainerEnv Env;
	g_Options.m_Env.m_Verbose = g_Options.m_Verbose;
	if(!Env.Init(pServer, g_Options.m_Env))
	{
		log_error("trainer", "не удалось инициализировать среду обучения");
		return 1;
	}

	log_info("trainer", "карта '%s', агентов %d, тиков на решение %d, макс. эпизод %d тиков",
		Env.MapName(), Trainer::NUM_AGENTS, Env.Config().m_FrameSkip, Env.Config().m_MaxEpisodeTicks);

	if(g_Options.m_DumpObs)
	{
		DumpObservation(Env);
		return 0;
	}
	if(g_Options.m_Smoke)
		return RunSmoke(Env);

	if(g_Options.m_SelfTestSteps > 0)
		return RunSelfTest(Env, g_Options.m_SelfTestSteps);

	return RunIpc(Env);
}

// ---------------------------------------------------------------------------------------------
int main(int argc, const char **argv)
{
	CCmdlineFix CmdlineFix(&argc, &argv);

	// Запуск без параметров = интерактивный мастер обучения.
	if(argc <= 1)
		return RunWizard();

	if(!ParseArgs(argc, argv))
		return 0;

	std::shared_ptr<ILogger> pStdoutLogger = std::shared_ptr<ILogger>(log_logger_stdout());
	std::shared_ptr<CFutureLogger> pFutureFileLogger = std::make_shared<CFutureLogger>();
	std::shared_ptr<CFutureLogger> pFutureConsoleLogger = std::make_shared<CFutureLogger>();
	std::shared_ptr<CFutureLogger> pFutureAssertionLogger = std::make_shared<CFutureLogger>();

	std::vector<std::shared_ptr<ILogger>> vpLoggers;
	vpLoggers.push_back(pStdoutLogger);
	vpLoggers.push_back(pFutureFileLogger);
	vpLoggers.push_back(pFutureConsoleLogger);
	vpLoggers.push_back(pFutureAssertionLogger);
	log_set_global_logger(log_logger_collection(std::move(vpLoggers)).release());

	if(MysqlInit() != 0)
	{
		log_error("trainer", "не удалось инициализировать MySQL");
		return -1;
	}

	CServer *pServer = CreateServer();
	pServer->SetLoggers(pFutureFileLogger, std::move(pStdoutLogger));

	IKernel *pKernel = IKernel::Create();
	pKernel->RegisterInterface(pServer);

	IEngine *pEngine = CreateEngine(GAME_NAME, pFutureConsoleLogger);
	pKernel->RegisterInterface(pEngine);

	// Свои аргументы в storage не передаём, чтобы он не ругался на --map/--ipc.
	IStorage *pStorage = CreateStorage(IStorage::EInitializationType::SERVER, 1, argv);
	if(!pStorage)
	{
		log_error("trainer", "не удалось инициализировать storage");
		return -1;
	}
	pKernel->RegisterInterface(pStorage);
	pFutureAssertionLogger->Set(CreateAssertionLogger(pStorage, GAME_NAME));

	IConsole *pConsole = CreateConsole(CFGFLAG_SERVER | CFGFLAG_ECON).release();
	pKernel->RegisterInterface(pConsole);

	IConfigManager *pConfigManager = CreateConfigManager();
	pKernel->RegisterInterface(pConfigManager);

	IEngineHttp *pEngineHttp = CreateEngineHttp();
	pKernel->RegisterInterface(pEngineHttp);
	pKernel->RegisterInterface(static_cast<IHttp *>(pEngineHttp), false);

	IEngineAntibot *pEngineAntibot = CreateEngineAntibot();
	pKernel->RegisterInterface(pEngineAntibot);
	pKernel->RegisterInterface(static_cast<IAntibot *>(pEngineAntibot), false);

	IGameServer *pGameServer = CreateGameServer();
	pKernel->RegisterInterface(pGameServer);

	pEngine->Init();
	pConsole->Init();
	pConfigManager->Init();
	pServer->RegisterCommands();

	ApplyTrainerConfig();

	// Включаем режим обучения: без пакетов и снапшотов, тики крутит среда.
	pServer->SetTrainingMode(true);
	pServer->SetTrainingEntry(&TrainingEntry);

	log_info("trainer", "запуск DDNet-Trainer, карта '%s'", g_Options.m_aMap);
	const int Ret = pServer->Run();

	delete pKernel;
	MysqlUninit();
	return Ret;
}
