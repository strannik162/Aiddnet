/* DDNet AI Sumo: обученный ИИ-персонаж на обычном сервере.
   Загружает политику (ai_policy.bin), строит наблюдение, считает MLP
   и применяет ввод к своему ти. */

#include "ai_player.h"

#include <base/io.h>
#include <base/logger.h>
#include <base/mem.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/console.h>
#include <engine/server.h>
#include <engine/server/server.h>
#include <engine/shared/config.h>
#include <engine/storage.h>

#include <game/collision.h>
#include <game/mapitems.h>
#include <game/server/entities/character.h>
#include <game/server/gamecontext.h>
#include <game/server/gamecontroller.h>
#include <game/server/player.h>
#include <game/version.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <system_error>
#include <vector>

#if defined(CONF_FAMILY_WINDOWS)
	#include <windows.h>
#endif

namespace
{
	constexpr int AI_CLIENT_ID = LEGACY_MAX_CLIENTS - 1;
	constexpr int GRID_RADIUS = 15;
	constexpr int GRID_SIZE = GRID_RADIUS * 2 + 1;
	constexpr int GRID_CELLS = GRID_SIZE * GRID_SIZE;
	constexpr int NUM_SCALARS = 36;
	constexpr int NUM_PLANES = 4;
	constexpr int GRID_INPUTS = GRID_CELLS * NUM_PLANES;
	constexpr int NUM_HEADS = 6;
	constexpr int MAX_HEAD_SIZE = 36;
	constexpr int SCAL_HIDDEN = 64;
	constexpr int MAX_HIDDEN = 512;
	constexpr int MAX_POLICY_BYTES = 16 * 1024 * 1024;

	enum
	{
		ACT_MOVE = 0,
		ACT_JUMP,
		ACT_HOOK,
		ACT_FIRE,
		ACT_AIM,
		ACT_WEAPON,
	};

	enum
	{
		S_VEL_X = 0, S_VEL_Y, S_GROUNDED, S_JUMPS, S_HOOK_STATE, S_HOOK_LEN,
		S_FREEZE, S_DEEP, S_LIVE, S_IN_FREEZE, S_ALIVE, S_WEAPON, S_AMMO,
		S_OPP_DX, S_OPP_DY, S_OPP_VEL_X, S_OPP_VEL_Y, S_OPP_GROUNDED, S_OPP_JUMPS,
		S_OPP_FREEZE, S_OPP_DEEP, S_OPP_LIVE, S_OPP_ALIVE, S_DIST, S_SIN, S_COS,
		S_EPISODE_T, S_HOOK_OPP, S_DIRECTION, S_HAZ_SELF, S_HAZ_OPP,
		S_SELF_TILE_FREEZE, S_OPP_TILE_FREEZE, S_X, S_Y, S_RESERVED,
	};

	struct SWeights
	{
		int m_Hidden = 0;
		int m_aHeadSizes[NUM_HEADS] = {3, 2, 2, 2, 36, 2};
		std::vector<float> m_FcGridW, m_FcGridB;
		std::vector<float> m_FcScalW, m_FcScalB;
		std::vector<float> m_TrunkW, m_TrunkB;
		// Память (формат v3): GRU-ячейка, порядок гейтов r, z, n.
		std::vector<float> m_GruWIh, m_GruWHh, m_GruBIh, m_GruBHh;
		std::vector<float> m_HeadW[NUM_HEADS], m_HeadB[NUM_HEADS];
	};

	struct SState
	{
		CGameContext *m_pGame = nullptr;
		int m_ClientId = -1;
		SWeights m_W;
		bool m_Loaded = false;

		float m_aScalars[NUM_SCALARS] = {};
		float m_aGrid[GRID_INPUTS] = {};
		float m_aCat[MAX_HIDDEN + SCAL_HIDDEN] = {};
		float m_aHidden[MAX_HIDDEN] = {};

		// Память: краткосрочная (сбрасывается при респавне) и долгая
		// («характер соперника», живёт всё время).
		bool m_Memory = false;
		bool m_LongMemory = false; // v3: есть долгая память; v4: только GRU
		float m_LongDecay = 0.995f;
		std::vector<float> m_aHShort, m_aHLong;
		int m_LastSpawnTick = -1;

		int m_FireToggle = 0;
		int m_Weapon = 0;
		int m_Ticks = 0;
		// Решения принимаются раз в N тиков — как при обучении (frameskip из файла).
		int m_DecideCounter = 0;
		int m_DecideInterval = 2;
		int m_aLastActions[NUM_HEADS] = {};

		std::vector<int16_t> m_aHazard;
		int m_HazardW = 0;
		int m_HazardH = 0;
	};

	constexpr int NUM_AI = 2;
	SState g_aAi[NUM_AI];
	SState *g_pAi = &g_aAi[0];
	int g_MatchResetTick = -1;

	bool IsHazardTile(int Tile)
	{
		return Tile == TILE_FREEZE || Tile == TILE_DFREEZE || Tile == TILE_LFREEZE || Tile == TILE_DEATH;
	}

	// ------------------------------------------------------------------
	// Чтение политики из ai_policy.bin (формат см. ai_sumo/export_policy.py)
	// ------------------------------------------------------------------
	bool ReadPolicyBytes(CGameContext *pGame, std::vector<char> &vData, const char *pFileName)
	{
#if defined(CONF_FAMILY_WINDOWS)
		// 1) Файл рядом с exe — работает при любом способе запуска.
		{
			wchar_t aPath[MAX_PATH * 4];
			const DWORD Len = GetModuleFileNameW(nullptr, aPath, DWORD(std::size(aPath)));
			if(Len > 0)
			{
				std::wstring Path(aPath, Len);
				const size_t Slash = Path.find_last_of(L"\\/");
				if(Slash != std::wstring::npos)
				{
					const std::wstring WideName(pFileName, pFileName + strlen(pFileName));
					std::wstring File = Path.substr(0, Slash + 1) + WideName;
					if(FILE *pFile = _wfopen(File.c_str(), L"rb"))
					{
						fseek(pFile, 0, SEEK_END);
						const long Size = ftell(pFile);
						fseek(pFile, 0, SEEK_SET);
						if(Size > 0 && Size <= MAX_POLICY_BYTES)
						{
							vData.resize(size_t(Size));
							const size_t Read = fread(vData.data(), 1, size_t(Size), pFile);
							fclose(pFile);
							if(Read == size_t(Size))
								return true;
						}
						else
						{
							fclose(pFile);
						}
					}
				}
			}
		}
#endif
		char aAltName[256];
		str_format(aAltName, sizeof(aAltName), "ai_sumo/%s", pFileName);
		const char *apNames[] = {pFileName, aAltName};
		for(const char *pName : apNames)
		{
			IOHANDLE File = pGame->Storage()->OpenFile(pName, IOFLAG_READ, IStorage::TYPE_ALL);
			if(!File)
				continue;
			const int Size = io_length(File);
			if(Size <= 0 || Size > MAX_POLICY_BYTES)
			{
				io_close(File);
				continue;
			}
			vData.resize(size_t(Size));
			io_read(File, vData.data(), Size);
			io_close(File);
			return true;
		}
		return false;
	}

	bool LoadPolicy(CGameContext *pGame, const char *pFileName)
	{
		std::vector<char> vData;
		if(!ReadPolicyBytes(pGame, vData, pFileName))
		{
			log_info("ai", "%s не найден — этот ИИ отключён", pFileName);
			return false;
		}

		size_t Offset = 0;
		auto ReadInt = [&](int &Value) {
			if(Offset + sizeof(int) > vData.size())
				return false;
			mem_copy(&Value, vData.data() + Offset, sizeof(int));
			Offset += sizeof(int);
			return true;
		};
		auto ReadFloats = [&](std::vector<float> &vOut, size_t Count) {
			if(Offset + Count * sizeof(float) > vData.size())
				return false;
			vOut.resize(Count);
			mem_copy(vOut.data(), vData.data() + Offset, Count * sizeof(float));
			Offset += Count * sizeof(float);
			return true;
		};

		if(vData.size() < 8 || mem_comp(vData.data(), "DAIP", 4) != 0)
		{
			log_error("ai", "%s: неверная сигнатура", pFileName);
			return false;
		}
		Offset = 4;

		int Version = 0, NumScalars = 0, Hidden = 0, Heads = 0, Frameskip = 2;
		if(!ReadInt(Version) || !ReadInt(NumScalars) || !ReadInt(Hidden) || !ReadInt(Heads) || !ReadInt(Frameskip))
			return false;
		const bool Memory = Version == 3 || Version == 4; // v4: только краткая память (GRU)
		const bool LongMemory = Version == 3;
		if((Version != 2 && Version != 3 && Version != 4) || NumScalars != NUM_SCALARS || Heads != NUM_HEADS || Hidden <= 0 || Hidden > MAX_HIDDEN)
		{
			log_error("ai", "%s: несовместимый формат (v%d, scal%d, hidden%d, heads%d). Пересоберите через export_policy.py", pFileName, Version, NumScalars, Hidden, Heads);
			return false;
		}
		g_pAi->m_DecideInterval = std::clamp(Frameskip, 1, 8);

		for(int i = 0; i < NUM_HEADS; i++)
		{
			int Size = 0;
			if(!ReadInt(Size) || Size <= 0 || Size > MAX_HEAD_SIZE)
				return false;
			g_pAi->m_W.m_aHeadSizes[i] = Size;
		}
		g_pAi->m_W.m_Hidden = Hidden;

		float LongDecay = 0.995f;
		if(Memory)
		{
			if(Offset + sizeof(float) > vData.size())
				return false;
			mem_copy(&LongDecay, vData.data() + Offset, sizeof(float));
			Offset += sizeof(float);
		}
		g_pAi->m_Memory = Memory;
		g_pAi->m_LongMemory = LongMemory;
		g_pAi->m_LongDecay = std::clamp(LongDecay, 0.0f, 0.99999f);

		const size_t TrunkInputs = size_t(Hidden) + SCAL_HIDDEN + (LongMemory ? size_t(Hidden) : 0);
		bool Ok = ReadFloats(g_pAi->m_W.m_FcGridW, size_t(Hidden) * GRID_INPUTS) &&
			  ReadFloats(g_pAi->m_W.m_FcGridB, Hidden) &&
			  ReadFloats(g_pAi->m_W.m_FcScalW, size_t(SCAL_HIDDEN) * NUM_SCALARS) &&
			  ReadFloats(g_pAi->m_W.m_FcScalB, SCAL_HIDDEN) &&
			  ReadFloats(g_pAi->m_W.m_TrunkW, size_t(Hidden) * TrunkInputs) &&
			  ReadFloats(g_pAi->m_W.m_TrunkB, Hidden);
		if(Memory && Ok)
		{
			Ok = ReadFloats(g_pAi->m_W.m_GruWIh, size_t(3) * Hidden * Hidden) &&
			     ReadFloats(g_pAi->m_W.m_GruWHh, size_t(3) * Hidden * Hidden) &&
			     ReadFloats(g_pAi->m_W.m_GruBIh, size_t(3) * Hidden) &&
			     ReadFloats(g_pAi->m_W.m_GruBHh, size_t(3) * Hidden);
		}
		for(int i = 0; i < NUM_HEADS && Ok; i++)
		{
			Ok = ReadFloats(g_pAi->m_W.m_HeadW[i], size_t(g_pAi->m_W.m_aHeadSizes[i]) * Hidden) &&
			     ReadFloats(g_pAi->m_W.m_HeadB[i], g_pAi->m_W.m_aHeadSizes[i]);
		}
		if(!Ok)
		{
			log_error("ai", "%s: обрезанный файл", pFileName);
			return false;
		}

		// Память: состояние сбрасываем при загрузке новой политики.
		g_pAi->m_aHShort.assign(size_t(Hidden), 0.0f);
		g_pAi->m_aHLong.assign(size_t(Hidden), 0.0f);
		g_pAi->m_LastSpawnTick = -1;

		log_info("ai", "политика: v%d, hidden=%d, голов=%d, прицел=%d, оружие=%d, решения раз в %d тик(а)%s",
			Version, Hidden, NUM_HEADS, g_pAi->m_W.m_aHeadSizes[4], g_pAi->m_W.m_aHeadSizes[5], g_pAi->m_DecideInterval,
			Memory ? ", память: GRU + долгая (характер соперника)" : "");
		return true;
	}

	// ------------------------------------------------------------------
	// Наблюдение
	// ------------------------------------------------------------------
	void BuildHazardField(CGameContext *pGame)
	{
		CCollision *pCollision = pGame->Collision();
		g_pAi->m_HazardW = pCollision->GetWidth();
		g_pAi->m_HazardH = pCollision->GetHeight();
		g_pAi->m_aHazard.assign(size_t(g_pAi->m_HazardW) * g_pAi->m_HazardH, 0x7FFF);

		std::vector<int> vQueue;
		vQueue.reserve(g_pAi->m_aHazard.size());
		for(int y = 0; y < g_pAi->m_HazardH; y++)
			for(int x = 0; x < g_pAi->m_HazardW; x++)
			{
				const int Index = y * g_pAi->m_HazardW + x;
				if(IsHazardTile(pCollision->GetIndex(x, y)) || IsHazardTile(pCollision->GetFrontIndex(x, y)))
				{
					g_pAi->m_aHazard[Index] = 0;
					vQueue.push_back(Index);
				}
			}
		for(size_t Head = 0; Head < vQueue.size(); Head++)
		{
			const int Index = vQueue[Head];
			const int x = Index % g_pAi->m_HazardW;
			const int y = Index / g_pAi->m_HazardW;
			const int Dist = g_pAi->m_aHazard[Index];
			const int aN[4][2] = {{x - 1, y}, {x + 1, y}, {x, y - 1}, {x, y + 1}};
			for(const auto &N : aN)
			{
				if(N[0] < 0 || N[1] < 0 || N[0] >= g_pAi->m_HazardW || N[1] >= g_pAi->m_HazardH)
					continue;
				const int NIndex = N[1] * g_pAi->m_HazardW + N[0];
				if(g_pAi->m_aHazard[NIndex] > Dist + 1)
				{
					g_pAi->m_aHazard[NIndex] = int16_t(Dist + 1);
					vQueue.push_back(NIndex);
				}
			}
		}
	}

	int HazardAt(vec2 Pos)
	{
		const int Tx = int(std::floor(Pos.x / 32.0f));
		const int Ty = int(std::floor(Pos.y / 32.0f));
		if(Tx < 0 || Ty < 0 || Tx >= g_pAi->m_HazardW || Ty >= g_pAi->m_HazardH)
			return 16;
		return std::min(int(g_pAi->m_aHazard[size_t(Ty) * g_pAi->m_HazardW + Tx]), 16);
	}

	CCharacter *FindOpponent(CGameContext *pGame, vec2 MyPos)
	{
		CCharacter *pBest = nullptr;
		float BestDist = 1e9f;
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			if(i == g_pAi->m_ClientId || pGame->m_apPlayers[i] == nullptr)
				continue;
			CCharacter *pChr = pGame->m_apPlayers[i]->GetCharacter();
			if(pChr == nullptr)
				continue;
			const float Dist = distance(pChr->m_Pos, MyPos);
			if(Dist < BestDist)
			{
				BestDist = Dist;
				pBest = pChr;
			}
		}
		return pBest;
	}

	void BuildObservation(CGameContext *pGame, CCharacter *pChr)
	{
		CCollision *pCollision = pGame->Collision();
		const CCharacterCore *pCore = pChr->Core();
		const vec2 Pos = pChr->m_Pos;
		CCharacter *pOpp = FindOpponent(pGame, Pos);
		const vec2 OppPos = pOpp != nullptr ? pOpp->m_Pos : Pos;
		const int OppId = pOpp != nullptr ? pOpp->GetPlayer()->GetCid() : -1;

		float *pS = g_pAi->m_aScalars;
		mem_zero(pS, sizeof(g_pAi->m_aScalars));
		pS[S_ALIVE] = 1.0f;
		pS[S_VEL_X] = pCore->m_Vel.x / 1000.0f;
		pS[S_VEL_Y] = pCore->m_Vel.y / 1000.0f;
		pS[S_GROUNDED] = pChr->IsGrounded() ? 1.0f : 0.0f;
		pS[S_JUMPS] = pCore->m_Jumps / 2.0f;
		pS[S_HOOK_STATE] = pCore->m_HookState / 5.0f;
		pS[S_HOOK_LEN] = std::min(distance(pCore->m_HookPos, Pos), 300.0f) / 300.0f;
		pS[S_FREEZE] = pChr->m_FreezeTime / 150.0f;
		pS[S_DEEP] = pCore->m_DeepFrozen ? 1.0f : 0.0f;
		pS[S_LIVE] = pCore->m_LiveFrozen ? 1.0f : 0.0f;
		pS[S_IN_FREEZE] = pCore->m_IsInFreeze ? 1.0f : 0.0f;
		pS[S_WEAPON] = pCore->m_ActiveWeapon / 5.0f;
		const int Ammo = pChr->GetWeaponAmmo(pChr->GetActiveWeapon());
		pS[S_AMMO] = Ammo < 0 ? 1.0f : float(std::min(Ammo, 50)) / 50.0f;
		pS[S_HOOK_OPP] = (OppId >= 0 && pCore->HookedPlayer() == OppId) ? 1.0f : 0.0f;
		pS[S_DIRECTION] = float(pCore->m_Direction);
		pS[S_SELF_TILE_FREEZE] = IsHazardTile(pCollision->GetTileIndex(pCollision->GetPureMapIndex(Pos))) ? 1.0f : 0.0f;
		pS[S_HAZ_SELF] = HazardAt(Pos) / 16.0f;
		pS[S_X] = Pos.x / 1000.0f;
		pS[S_Y] = Pos.y / 1000.0f;
		// Прогресс «эпизода» как при обучении: от спавна до 500 тиков.
		// В обучении эпизод жил максимум 500 тиков, а на живом сервере он не
		// кончается никогда: без остатка через 10 секунд признак навсегда
		// залипал в 1.0 — состояние, которого в обучении почти не было.
		int EpisodeTicks = pGame->Server()->Tick() - pChr->m_SpawnTick;
		EpisodeTicks %= 500;
		pS[S_EPISODE_T] = std::clamp(EpisodeTicks / 500.0f, 0.0f, 1.0f);

		if(pOpp != nullptr)
		{
			const CCharacterCore *pOppCore = pOpp->Core();
			pS[S_OPP_ALIVE] = 1.0f;
			pS[S_OPP_VEL_X] = pOppCore->m_Vel.x / 1000.0f;
			pS[S_OPP_VEL_Y] = pOppCore->m_Vel.y / 1000.0f;
			pS[S_OPP_GROUNDED] = pOpp->IsGrounded() ? 1.0f : 0.0f;
			pS[S_OPP_JUMPS] = pOppCore->m_Jumps / 2.0f;
			pS[S_OPP_FREEZE] = pOpp->m_FreezeTime / 150.0f;
			pS[S_OPP_DEEP] = pOppCore->m_DeepFrozen ? 1.0f : 0.0f;
			pS[S_OPP_LIVE] = pOppCore->m_LiveFrozen ? 1.0f : 0.0f;
			pS[S_OPP_TILE_FREEZE] = IsHazardTile(pCollision->GetTileIndex(pCollision->GetPureMapIndex(OppPos))) ? 1.0f : 0.0f;
			pS[S_HAZ_OPP] = HazardAt(OppPos) / 16.0f;
		}

		const vec2 Rel = OppPos - Pos;
		pS[S_OPP_DX] = Rel.x / 512.0f;
		pS[S_OPP_DY] = Rel.y / 512.0f;
		const float Dist = distance(Pos, OppPos);
		pS[S_DIST] = pOpp != nullptr ? Dist / 512.0f : 1.0f;
		const float Angle = std::atan2(Rel.y, Rel.x);
		pS[S_SIN] = pOpp != nullptr ? std::sin(Angle) : 0.0f;
		pS[S_COS] = pOpp != nullptr ? std::cos(Angle) : 1.0f;

		// --- локальная сетка 31x31 ---
		const int Cx = int(std::floor(Pos.x / 32.0f));
		const int Cy = int(std::floor(Pos.y / 32.0f));
		const int W = pCollision->GetWidth();
		const int H = pCollision->GetHeight();
		// Без противника не подсвечиваем его клетку (иначе фантом в своей).
		const int Ox = pOpp != nullptr ? int(std::floor(OppPos.x / 32.0f)) : 1000000;
		const int Oy = pOpp != nullptr ? int(std::floor(OppPos.y / 32.0f)) : 1000000;

		float *pG = g_pAi->m_aGrid;
		mem_zero(pG, sizeof(g_pAi->m_aGrid));

		for(int gy = 0; gy < GRID_SIZE; gy++)
		{
			for(int gx = 0; gx < GRID_SIZE; gx++)
			{
				const int Tx = Cx + gx - GRID_RADIUS;
				const int Ty = Cy + gy - GRID_RADIUS;
				bool Solid = false, NoHook = false, Hazard = false;
				if(Tx < 0 || Ty < 0 || Tx >= W || Ty >= H)
				{
					Solid = true;
				}
				else
				{
					const int Tile = pCollision->GetIndex(Tx, Ty);
					const int Front = pCollision->GetFrontIndex(Tx, Ty);
					if(Tile == TILE_SOLID)
						Solid = true;
					else if(Tile == TILE_NOHOOK)
					{
						Solid = true;
						NoHook = true;
					}
					if(IsHazardTile(Tile) || IsHazardTile(Front))
						Hazard = true;
				}
				const bool Opp = (Tx == Ox && Ty == Oy);
				const int Cell = (gy * GRID_SIZE + gx) * NUM_PLANES;
				pG[Cell + 0] = Solid ? 1.0f : 0.0f;
				pG[Cell + 1] = NoHook ? 1.0f : 0.0f;
				pG[Cell + 2] = Hazard ? 1.0f : 0.0f;
				pG[Cell + 3] = Opp ? 1.0f : 0.0f;
			}
		}
	}

	// ------------------------------------------------------------------
	// Инференс
	// ------------------------------------------------------------------
	void LinearReLU(const std::vector<float> &vW, const std::vector<float> &vB,
		const float *pX, float *pY, int Out, int In)
	{
		for(int o = 0; o < Out; o++)
		{
			float Sum = vB[size_t(o)];
			const float *pRow = vW.data() + size_t(o) * In;
			for(int i = 0; i < In; i++)
				Sum += pRow[i] * pX[i];
			pY[o] = Sum > 0.0f ? Sum : 0.0f;
		}
	}

	void Forward(int aActions[NUM_HEADS])
	{
		const SWeights &W = g_pAi->m_W;
		const int Hidden = W.m_Hidden;

		float aGridHidden[MAX_HIDDEN];
		float aScalHidden[SCAL_HIDDEN];
		float aCat[MAX_HIDDEN + SCAL_HIDDEN + MAX_HIDDEN];

		LinearReLU(W.m_FcGridW, W.m_FcGridB, g_pAi->m_aGrid, aGridHidden, Hidden, GRID_INPUTS);
		LinearReLU(W.m_FcScalW, W.m_FcScalB, g_pAi->m_aScalars, aScalHidden, SCAL_HIDDEN, NUM_SCALARS);

		for(int i = 0; i < Hidden; i++)
			aCat[i] = aGridHidden[i];
		for(int i = 0; i < SCAL_HIDDEN; i++)
			aCat[Hidden + i] = aScalHidden[i];

		int TrunkInputs = Hidden + SCAL_HIDDEN;
		if(g_pAi->m_LongMemory)
		{
			// Долгая память («характер соперника») идёт прямо на вход ствола (только v3).
			for(int i = 0; i < Hidden; i++)
				aCat[Hidden + SCAL_HIDDEN + i] = g_pAi->m_aHLong.empty() ? 0.0f : g_pAi->m_aHLong[size_t(i)];
			TrunkInputs += Hidden;
		}

		float aTrunk[MAX_HIDDEN];
		LinearReLU(W.m_TrunkW, W.m_TrunkB, aCat, aTrunk, Hidden, TrunkInputs);

		float aFeature[MAX_HIDDEN];
		if(g_pAi->m_Memory && g_pAi->m_aHShort.size() == size_t(Hidden))
		{
			// Краткосрочная память: GRU-ячейка (порядок гейтов r, z, n — как в PyTorch).
			const int Gates = 3 * Hidden;
			float aGI[3 * MAX_HIDDEN];
			float aGH[3 * MAX_HIDDEN];
			for(int g = 0; g < Gates; g++)
			{
				float SumI = W.m_GruBIh[size_t(g)];
				const float *pRowI = W.m_GruWIh.data() + size_t(g) * Hidden;
				for(int i = 0; i < Hidden; i++)
					SumI += pRowI[i] * aTrunk[i];

				float SumH = W.m_GruBHh[size_t(g)];
				const float *pRowH = W.m_GruWHh.data() + size_t(g) * Hidden;
				for(int i = 0; i < Hidden; i++)
					SumH += pRowH[i] * g_pAi->m_aHShort[size_t(i)];

				aGI[g] = SumI;
				aGH[g] = SumH;
			}
			for(int i = 0; i < Hidden; i++)
			{
				const float R = 1.0f / (1.0f + std::exp(-(aGI[i] + aGH[i])));
				const float Z = 1.0f / (1.0f + std::exp(-(aGI[Hidden + i] + aGH[Hidden + i])));
				const float N = std::tanh(aGI[2 * Hidden + i] + R * aGH[2 * Hidden + i]);
				const float Prev = g_pAi->m_aHShort[size_t(i)];
				aFeature[i] = (1.0f - Z) * N + Z * Prev;
			}
			// Обновляем оба состояния.
			for(int i = 0; i < Hidden; i++)
			{
				g_pAi->m_aHShort[size_t(i)] = aFeature[i];
				if(g_pAi->m_LongMemory)
					g_pAi->m_aHLong[size_t(i)] = g_pAi->m_LongDecay * g_pAi->m_aHLong[size_t(i)] +
								  (1.0f - g_pAi->m_LongDecay) * aFeature[i];
			}
		}
		else
		{
			for(int i = 0; i < Hidden; i++)
				aFeature[i] = aTrunk[i];
		}

		for(int h = 0; h < NUM_HEADS; h++)
		{
			const int Size = W.m_aHeadSizes[h];
			float aLogits[MAX_HEAD_SIZE];
			for(int o = 0; o < Size; o++)
			{
				float Sum = W.m_HeadB[h][size_t(o)];
				const float *pRow = W.m_HeadW[h].data() + size_t(o) * Hidden;
				for(int i = 0; i < Hidden; i++)
					Sum += pRow[i] * aFeature[i];
				aLogits[o] = Sum;
			}

			// Детерминированный выбор (argmax): без случайных глупостей.
			int Chosen = 0;
			for(int o = 1; o < Size; o++)
				if(aLogits[o] > aLogits[Chosen])
					Chosen = o;
			aActions[h] = Chosen;
		}
	}

	void ApplyActions(CGameContext *pGame, const int *pActions, bool FireTap)
	{
		CNetObj_PlayerInput Input;
		mem_zero(&Input, sizeof(Input));

		const int Move = pActions[ACT_MOVE];
		Input.m_Direction = Move == 1 ? -1 : (Move == 2 ? 1 : 0);
		Input.m_Jump = pActions[ACT_JUMP] ? 1 : 0;
		Input.m_Hook = pActions[ACT_HOOK] ? 1 : 0;

		// Как при обучении: огонь нажимается на первом тике решения
		// и отпускается на втором — получается ровно одно нажатие.
		Input.m_Fire = (FireTap && pActions[ACT_FIRE]) ? 1 : 0;

		const int Aim = std::clamp(pActions[ACT_AIM], 0, 35);
		const float Angle = Aim * (2.0f * 3.14159265f / 36.0f);
		Input.m_TargetX = int(std::cos(Angle) * 256.0f);
		Input.m_TargetY = int(std::sin(Angle) * 256.0f);
		if(Input.m_TargetX == 0 && Input.m_TargetY == 0)
			Input.m_TargetY = -1;

		// 0 = молоток, 1 = пистолет (пистолет по умолчанию на спавне — нужен выбор).
		Input.m_WantedWeapon = pActions[ACT_WEAPON] == 0 ? 1 : 2;

		Input.m_PlayerFlags = 0;

		pGame->OnClientPredictedEarlyInput(g_pAi->m_ClientId, &Input);
		// КРИТИЧНО: HandleWeaponSwitch() и FireWeapon() вызываются только из
		// OnDirectInput — без этого вызова ИИ никогда не переключает оружие
		// и никогда не бьёт молотком/не стреляет.
		pGame->OnClientDirectInput(g_pAi->m_ClientId, &Input);
		pGame->OnClientPredictedInput(g_pAi->m_ClientId, &Input);
	}

	// ------------------------------------------------------------------
	// Запись боёв для обучения «тени» игрока.
	// Пишем ровно то, что видит ИИ, и то, что нажал человек: пара
	// (наблюдение -> действие), по которой потом учится клон.
	// ------------------------------------------------------------------
	constexpr size_t GHOST_GRID_BITS = size_t(GRID_INPUTS);
	constexpr size_t GHOST_GRID_BYTES = (GHOST_GRID_BITS + 7) / 8;

	struct SGhostHeader
	{
		char m_aMagic[4];
		int m_Version;
		int m_IpcUnused;
		int m_NumScalars;
		int m_GridBits;
		int m_NumActions;
	};

	struct SGhostRecord
	{
		float m_aScalars[NUM_SCALARS];
		unsigned char m_aGridBits[GHOST_GRID_BYTES];
		signed char m_aActions[NUM_HEADS];
	};

	std::FILE *g_pGhostFile = nullptr;
	std::FILE *g_apPlayerGhostFile[MAX_CLIENTS] = {};
	int g_PlayerGhostTarget = -1;
	int g_PlayerGhostSelf = -1;
	long long g_GhostRecords = 0;
	int g_GhostCounter = 0;

	void SafeGhostName(const char *pName, char *pOut, size_t OutSize)
	{
		size_t j = 0;
		for(size_t i = 0; pName[i] != '\0' && j + 1 < OutSize && j < 48; i++)
		{
			const unsigned char c = (unsigned char)pName[i];
			const bool Ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
				(c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
			pOut[j++] = Ok ? (char)c : '_';
		}
		if(j == 0)
		{
			pOut[j++] = 'p';
			pOut[j++] = 'l';
			pOut[j++] = 'a';
			pOut[j++] = 'y';
			pOut[j++] = 'e';
			pOut[j++] = 'r';
		}
		pOut[j] = '\0';
	}

	bool OpenPlayerGhost(CGameContext *pGame, int ClientId)
	{
		if(ClientId < 0 || ClientId >= MAX_CLIENTS)
			return false;
		char aSafe[64];
		SafeGhostName(pGame->Server()->ClientName(ClientId), aSafe, sizeof(aSafe));
		char aDir[160];
		str_format(aDir, sizeof(aDir), "ghosts/%s_%d", aSafe, ClientId);
		std::error_code Ec;
		std::filesystem::create_directories(aDir, Ec);

		char aPath[256];
		str_format(aPath, sizeof(aPath), "%s/shadow.bin", aDir);
		std::FILE *pFile = std::fopen(aPath, "ab+");
		if(pFile == nullptr)
		{
			log_error("ai", "не удалось открыть %s", aPath);
			return false;
		}
		std::fseek(pFile, 0, SEEK_END);
		if(std::ftell(pFile) == 0)
		{
			SGhostHeader Header = {{'G', 'D', 'A', 'T'}, 1, int(sizeof(SGhostRecord)), NUM_SCALARS, int(GHOST_GRID_BITS), NUM_HEADS};
			std::fwrite(&Header, sizeof(Header), 1, pFile);
		}
		std::fflush(pFile);
		g_apPlayerGhostFile[ClientId] = pFile;
		log_info("ai", "тень пишется: %s", aPath);
		return true;
	}

	void ClosePlayerGhosts()
	{
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			if(g_apPlayerGhostFile[i] != nullptr)
			{
				std::fflush(g_apPlayerGhostFile[i]);
				std::fclose(g_apPlayerGhostFile[i]);
				g_apPlayerGhostFile[i] = nullptr;
			}
		}
		g_PlayerGhostTarget = -1;
		g_PlayerGhostSelf = -1;
	}

	void GhostOpen()
	{
		if(g_pGhostFile != nullptr || g_Config.m_SvAiRecord == 0)
			return;
		g_pGhostFile = std::fopen("ai_ghost.bin", "ab+");
		if(g_pGhostFile == nullptr)
		{
			log_error("ai", "не удалось открыть ai_ghost.bin для записи");
			return;
		}
		std::fseek(g_pGhostFile, 0, SEEK_END);
		if(std::ftell(g_pGhostFile) == 0)
		{
			SGhostHeader Header = {{'G', 'D', 'A', 'T'}, 1, int(sizeof(SGhostRecord)), NUM_SCALARS, int(GHOST_GRID_BITS), NUM_HEADS};
			std::fwrite(&Header, sizeof(Header), 1, g_pGhostFile);
		}
		std::fflush(g_pGhostFile);
		log_info("ai", "запись боёв включена: ai_ghost.bin");
	}

	void GhostRecord(CGameContext *pGame)
	{
		const bool PerPlayer = g_PlayerGhostTarget >= 0 || g_PlayerGhostSelf >= 0;
		if(g_Config.m_SvAiRecord == 0 && !PerPlayer)
			return;
		if(!PerPlayer)
		{
			GhostOpen();
			if(g_pGhostFile == nullptr)
				return;
		}
		g_GhostCounter = (g_GhostCounter + 1) % std::max(1, g_pAi->m_DecideInterval);
		if(g_GhostCounter != 0)
			return;

		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			const bool Selected = i == g_PlayerGhostTarget || i == g_PlayerGhostSelf;

			if(PerPlayer)
			{
				// В режиме /shadow пишем только выбранного игрока и автора команды.
				if(!Selected)
					continue;
			}
			else
			{
				const bool IsAi = i == AI_CLIENT_ID;
				if(IsAi && g_Config.m_SvAiRecord < 2)
					continue;
			}

			CPlayer *pPlayer = pGame->m_apPlayers[i];
			if(pPlayer == nullptr || pPlayer->GetTeam() == TEAM_SPECTATORS)
				continue;
			CCharacter *pChr = pPlayer->GetCharacter();
			if(pChr == nullptr)
				continue;

			if(!PerPlayer)
			{
				// Фильтр: писать только выбранного игрока (по client id или нику).
				if(g_Config.m_SvAiRecordClient >= 0 && i != g_Config.m_SvAiRecordClient)
					continue;
				if(g_Config.m_SvAiRecordName[0] != '\0' &&
					str_comp_nocase(pGame->Server()->ClientName(i), g_Config.m_SvAiRecordName) != 0)
					continue;
			}

			// Наблюдение строится вокруг этого персонажа — тот же код, что у ИИ.
			BuildObservation(pGame, pChr);

			const CNetObj_PlayerInput &In = pChr->Input();
			signed char aActions[NUM_HEADS];
			aActions[ACT_MOVE] = In.m_Direction < 0 ? 1 : (In.m_Direction > 0 ? 2 : 0);
			aActions[ACT_JUMP] = In.m_Jump != 0 ? 1 : 0;
			aActions[ACT_HOOK] = In.m_Hook != 0 ? 1 : 0;
			aActions[ACT_FIRE] = (In.m_Fire & 1) ? 1 : 0;
			const float Angle = std::atan2(float(In.m_TargetY), float(In.m_TargetX));
			int Aim = int(std::lround(Angle / (2.0f * 3.14159265f / 36.0f)));
			Aim = ((Aim % 36) + 36) % 36;
			aActions[ACT_AIM] = (signed char)Aim;
			aActions[ACT_WEAPON] = In.m_WantedWeapon == 2 ? 1 : 0;

			SGhostRecord Rec;
			mem_copy(Rec.m_aScalars, g_pAi->m_aScalars, sizeof(Rec.m_aScalars));
			mem_zero(Rec.m_aGridBits, sizeof(Rec.m_aGridBits));
			for(size_t Bit = 0; Bit < GHOST_GRID_BITS; Bit++)
			{
				if(g_pAi->m_aGrid[Bit] > 0.5f)
					Rec.m_aGridBits[Bit >> 3] |= (unsigned char)(1u << (Bit & 7u));
			}
			mem_copy(Rec.m_aActions, aActions, sizeof(Rec.m_aActions));

			if(g_Config.m_SvAiRecord > 0 && g_pGhostFile != nullptr &&
				std::fwrite(&Rec, sizeof(Rec), 1, g_pGhostFile) == 1)
				g_GhostRecords++;

			if(Selected && g_apPlayerGhostFile[i] != nullptr &&
				std::fwrite(&Rec, sizeof(Rec), 1, g_apPlayerGhostFile[i]) == 1)
				g_GhostRecords++;
		}
		if(g_pGhostFile != nullptr)
			std::fflush(g_pGhostFile);
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			if(g_apPlayerGhostFile[i] != nullptr)
				std::fflush(g_apPlayerGhostFile[i]);
		}
	}
}

	bool FindSafeSpawn(CGameContext *pGame, const vec2 &Near, int AiIndex, vec2 &Out)
	{
		CCollision *pCol = pGame->Collision();
		const int W = pCol->GetWidth();
		const int H = pCol->GetHeight();
		float BestScore = -1e9f;
		bool Found = false;
		for(int y = 0; y < H; y++)
		{
			for(int x = 0; x < W; x++)
			{
				const vec2 Pos(x * 32.0f + 16.0f, y * 32.0f + 16.0f);
				// Только внутри арены и только там, где под ногами есть земля:
				// иначе ИИ спавнится в пустоте за картой и сразу падает.
				if(x < W / 4 || y < H / 4 || x >= W * 3 / 4 || y >= H * 3 / 4)
					continue;
				if(HazardAt(Pos) < 4)
					continue;
				const int Index = pCol->GetPureMapIndex(Pos);
				const int Tile = pCol->GetTileIndex(Index);
				const int Front = pCol->GetFrontIndex(x, y);
				if(Tile == TILE_SOLID || Tile == TILE_NOHOOK || Front == TILE_SOLID || Front == TILE_NOHOOK)
					continue;
				if(pCol->GetIndex(x, y + 1) != TILE_SOLID)
					continue;

				// Не спавним второго ИИ вплотную к первому.
				float OtherDist = 1e9f;
				for(int j = 0; j < NUM_AI; j++)
				{
					if(j == AiIndex || !g_aAi[j].m_Loaded)
						continue;
					CPlayer *pOther = pGame->m_apPlayers[g_aAi[j].m_ClientId];
					CCharacter *pOtherChr = pOther != nullptr ? pOther->GetCharacter() : nullptr;
					if(pOtherChr != nullptr)
						OtherDist = std::min(OtherDist, distance(Pos, pOtherChr->m_Pos));
				}
				if(OtherDist < 160.0f)
					continue;

				const float Score = AiIndex == 0 ? -distance(Pos, Near) : OtherDist;
				if(Score > BestScore)
				{
					BestScore = Score;
					Out = Pos;
					Found = true;
				}
			}
		}
		return Found;
	}

	void SpawnAi(CGameContext *pGame, SState *pAi, int AiIndex)
	{
		CPlayer *pPlayer = pGame->m_apPlayers[pAi->m_ClientId];
		if(pPlayer == nullptr)
			return;

		pPlayer->SetTeeInfos("default", false, 0, 0);
		vec2 SpawnPos;
		if(pGame->m_pController->CanSpawn(TEAM_GAME, &SpawnPos, pAi->m_ClientId))
			pPlayer->ForceSpawn(SpawnPos);
		else
			pPlayer->Respawn();
		log_info("ai", "спавн AI%d pos=(%.0f,%.0f)", AiIndex + 1, SpawnPos.x, SpawnPos.y);

		pAi->m_FireToggle = 0;
		pAi->m_Ticks = 0;
		pAi->m_DecideCounter = 0;
		for(int i = 0; i < NUM_HEADS; i++)
			pAi->m_aLastActions[i] = 0;
		std::fill(pAi->m_aHShort.begin(), pAi->m_aHShort.end(), 0.0f);
		pAi->m_LastSpawnTick = -1;
	}

	void ResetMatch(CGameContext *pGame)
	{
		// Убиваем обоих, чтобы следующий раунд начался с чистых спавнов.
		for(int idx = 0; idx < NUM_AI; idx++)
		{
			SState *pAi = &g_aAi[idx];
			if(!pAi->m_Loaded)
				continue;
			CPlayer *pPlayer = pGame->m_apPlayers[pAi->m_ClientId];
			if(pPlayer != nullptr && pPlayer->GetCharacter() != nullptr)
				pPlayer->KillCharacter(WEAPON_GAME, false);
		}
		for(int idx = 0; idx < NUM_AI; idx++)
		{
			SState *pAi = &g_aAi[idx];
			if(!pAi->m_Loaded)
				continue;
			g_pAi = pAi;
			SpawnAi(pGame, pAi, idx);
		}
		g_MatchResetTick = -1;
	}

void AiGhost_StartRecording(CGameContext *pGame, int TargetClientId, int SelfClientId)
{
	ClosePlayerGhosts();
	if(pGame == nullptr)
		return;
	if(TargetClientId >= 0 && TargetClientId < MAX_CLIENTS)
		OpenPlayerGhost(pGame, TargetClientId);
	if(SelfClientId >= 0 && SelfClientId < MAX_CLIENTS && SelfClientId != TargetClientId)
		OpenPlayerGhost(pGame, SelfClientId);
	g_PlayerGhostTarget = TargetClientId;
	g_PlayerGhostSelf = SelfClientId;
}

void AiGhost_StopRecording()
{
	ClosePlayerGhosts();
}

void AiPlayer_Init(CGameContext *pGame)
{
	if(pGame == nullptr)
		return;
	// В тренажёре ИИ-персонаж не нужен: там свои два агента.
	if(pGame->Server()->TrainingMode())
		return;

	CServer *pServer = static_cast<CServer *>(pGame->Server());
	for(int idx = 0; idx < NUM_AI; idx++)
	{
		SState *pAi = &g_aAi[idx];
		g_pAi = pAi;
		pAi->m_ClientId = LEGACY_MAX_CLIENTS - 1 - idx;

		if(pAi->m_pGame != pGame)
		{
			pAi->m_pGame = pGame;
			pAi->m_Loaded = false;
		}
		const char *pPolicy = idx == 0 ? "ai_policy.bin" : "ai_policy_8m.bin";
		if(!pAi->m_Loaded)
		{
			if(!LoadPolicy(pGame, pPolicy))
				continue;
		}
		BuildHazardField(pGame);

		CServer::CClient &Client = pServer->m_aClients[pAi->m_ClientId];
		Client.m_State = CServer::CClient::STATE_INGAME;
		Client.m_IngameBeforeRejoin = false;
		str_copy(Client.m_aName, idx == 0 ? "AI 5M" : "AI 8M");
		Client.m_aClan[0] = '\0';
		Client.m_Country = -1;
		Client.m_Sixup = false;
		Client.m_DDNetVersion = DDNET_VERSION_NUMBER;
		Client.m_DDNetVersionSettled = true;
		Client.m_Latency = 0;
		pServer->m_aPrevStates[pAi->m_ClientId] = CServer::CClient::STATE_INGAME;

		pGame->m_aPlayerHasInput[pAi->m_ClientId] = true;
		mem_zero(&pGame->m_aLastPlayerInput[pAi->m_ClientId], sizeof(CNetObj_PlayerInput));
		pGame->m_aTeamMapping[pAi->m_ClientId] = -1;

		CPlayer *pPlayer = pGame->CreatePlayer(pAi->m_ClientId, TEAM_GAME, false, -1);
		if(pPlayer == nullptr)
			continue;
		SpawnAi(pGame, pAi, idx);
		pAi->m_Loaded = true;
		log_info("ai", "ИИ-%d на сервере (клиент %d, %s)", idx + 1, pAi->m_ClientId, pPolicy);
	}
}

void AiPlayer_Tick()
{
	bool AnyTerminal = false;
	CGameContext *pGame = nullptr;

	for(int idx = 0; idx < NUM_AI; idx++)
	{
		SState *pAi = &g_aAi[idx];
		g_pAi = pAi;
		if(!pAi->m_Loaded || pAi->m_pGame == nullptr)
			continue;
		if(pGame == nullptr)
			pGame = pAi->m_pGame;

		CPlayer *pPlayer = pGame->m_apPlayers[pAi->m_ClientId];
		if(pPlayer == nullptr)
		{
			AnyTerminal = true;
			continue;
		}
		CCharacter *pChr = pPlayer->GetCharacter();
		if(pChr == nullptr)
		{
			AnyTerminal = true;
			continue;
		}
		const CCharacterCore *pCore = pChr->Core();
		if(pChr->m_FreezeTime > 0 || pCore->m_DeepFrozen || pCore->m_LiveFrozen)
			AnyTerminal = true;

		// Респавн — краткосрочная память обнуляется, долгая остаётся.
		if(pAi->m_Memory && pChr->m_SpawnTick != pAi->m_LastSpawnTick)
		{
			pAi->m_LastSpawnTick = pChr->m_SpawnTick;
			std::fill(pAi->m_aHShort.begin(), pAi->m_aHShort.end(), 0.0f);
		}

		pPlayer->m_LastPlaytime = time_get(); // иначе сервер помечает ИИ как AFK
		pAi->m_Ticks++;

		const int Interval = g_Config.m_SvAiInterval > 0 ? g_Config.m_SvAiInterval : pAi->m_DecideInterval;
		pAi->m_DecideCounter = (pAi->m_DecideCounter + 1) % std::max(1, Interval);
		const bool Decide = pAi->m_DecideCounter == 0;
		if(Decide)
		{
			BuildObservation(pGame, pChr);
			Forward(pAi->m_aLastActions);
		}
		ApplyActions(pGame, pAi->m_aLastActions, Decide);

		if(g_Config.m_SvAiDebug && Decide && (pAi->m_Ticks % 100) < Interval)
		{
			CCharacter *pOpp = FindOpponent(pGame, pChr->m_Pos);
			const float Dist = pOpp != nullptr ? distance(pOpp->m_Pos, pChr->m_Pos) : -1.0f;
			log_info("ai", "AI%d dist=%.0f opp=%d act=[move %d, jump %d, hook %d, fire %d, aim %d, weap %d] pos=(%.0f,%.0f)",
				idx + 1, Dist, pOpp != nullptr ? pOpp->GetPlayer()->GetCid() : -1,
				pAi->m_aLastActions[0], pAi->m_aLastActions[1], pAi->m_aLastActions[2],
				pAi->m_aLastActions[3], pAi->m_aLastActions[4], pAi->m_aLastActions[5],
				pChr->m_Pos.x, pChr->m_Pos.y);
		}
	}

	if(pGame == nullptr)
		return;

	// Пишем наблюдения/действия игроков в ai_ghost.bin для «тени».
	if(g_aAi[0].m_Loaded)
	{
		g_pAi = &g_aAi[0];
		GhostRecord(pGame);
	}

	if(AnyTerminal && g_MatchResetTick < 0)
		g_MatchResetTick = pGame->Server()->Tick() + pGame->Server()->TickSpeed() * 2;

	if(g_MatchResetTick >= 0 && pGame->Server()->Tick() >= g_MatchResetTick)
		ResetMatch(pGame);
}

// ---------------------------------------------------------------------------
// Счётчик попаданий: позволяет среде давать награду за реальные толчки.
// ---------------------------------------------------------------------------
namespace
{
	int g_aHits[MAX_CLIENTS] = {};
}

void AiHits_Record(int Attacker)
{
	if(Attacker >= 0 && Attacker < MAX_CLIENTS)
		g_aHits[Attacker]++;
}

int AiHits_Take(int ClientId)
{
	if(ClientId < 0 || ClientId >= MAX_CLIENTS)
		return 0;
	const int Value = g_aHits[ClientId];
	g_aHits[ClientId] = 0;
	return Value;
}
