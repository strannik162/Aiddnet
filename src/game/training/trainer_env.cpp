/* (c) DDNet AI Sumo Trainer. Реализация среды обучения. */
#include "trainer_env.h"

#include <base/logger.h>
#include <base/math.h>
#include <base/mem.h>
#include <base/str.h>

#include <engine/server.h>
#include <engine/server/server.h>
#include <engine/shared/config.h>

#include <game/collision.h>
#include <game/gamecore.h>
#include <game/mapitems.h>
#include <game/server/entities/character.h>
#include <game/server/gamecontext.h>
#include <game/server/gamecontroller.h>
#include <game/server/ai_player.h>
#include <game/server/player.h>
#include <game/version.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Trainer
{
	const int g_aActionSizes[NUM_ACTION_HEADS] = {3, 2, 2, 2, 36, 2};

	static constexpr float SHAPING_GAMMA = 0.99f;

	static bool IsHazardTile(int Tile)
	{
		return Tile == TILE_FREEZE || Tile == TILE_DFREEZE || Tile == TILE_LFREEZE || Tile == TILE_DEATH;
	}

	CTrainerEnv::CTrainerEnv() = default;
	CTrainerEnv::~CTrainerEnv() = default;

	bool CTrainerEnv::Init(CServer *pServer, const SConfig &Config)
	{
		if(pServer == nullptr)
			return false;

		m_pServer = pServer;
		m_pGame = static_cast<CGameContext *>(pServer->GameServer());
		if(m_pGame == nullptr || m_pGame->Collision() == nullptr || m_pGame->m_pController == nullptr)
			return false;

		m_Config = Config;
		if(m_Config.m_FrameSkip < 1)
			m_Config.m_FrameSkip = 1;
		if(m_Config.m_MaxEpisodeTicks < 10)
			m_Config.m_MaxEpisodeTicks = 10;

		m_RngState = Config.m_Seed != 0 ? Config.m_Seed : 1;

		str_copy(m_aMapName, m_pGame->Map()->BaseName(), sizeof(m_aMapName));

		// Оба "клиента" — виртуальные, без сети. Помечаем их как играющих,
		// иначе CPlayer::Tick и часть игровой логики не работают.
		for(int i = 0; i < NUM_AGENTS; i++)
		{
			CServer::CClient &Client = m_pServer->m_aClients[i];
			Client.m_State = CServer::CClient::STATE_INGAME;
			Client.m_IngameBeforeRejoin = false;
			str_copy(Client.m_aName, i == 0 ? "AI-Red" : "AI-Blue");
			Client.m_aClan[0] = '\0';
			Client.m_Country = -1;
			Client.m_Sixup = false;
			Client.m_GotDDNetVersionPacket = false;
			Client.m_DDNetVersion = DDNET_VERSION_NUMBER;
			Client.m_DDNetVersionSettled = true;
			Client.m_Latency = 0;
			Client.m_Flags = 0;
			m_pServer->m_aPrevStates[i] = CServer::CClient::STATE_INGAME;

			m_pGame->m_aPlayerHasInput[i] = true;
			mem_zero(&m_pGame->m_aLastPlayerInput[i], sizeof(CNetObj_PlayerInput));
			m_pGame->m_aTeamMapping[i] = -1;

			CPlayer *pPlayer = m_pGame->CreatePlayer(i, TEAM_GAME, false, -1);
			if(pPlayer == nullptr)
				return false;
			m_apPlayers[i] = pPlayer;
		}

		BuildHazardField();

		m_EpisodeIndex = 0;
		m_aWins[0] = m_aWins[1] = 0;
		m_Timeouts = 0;
		Reset();
		return true;
	}

	// ---------------------------------------------------------------------
	// Генерация случайных чисел (детерминированно от seed).
	// ---------------------------------------------------------------------
	float CTrainerEnv::NextFloat() const
	{
		// xorshift32
		m_RngState ^= m_RngState << 13;
		m_RngState ^= m_RngState >> 17;
		m_RngState ^= m_RngState << 5;
		return (m_RngState & 0x00FFFFFFu) / float(0x01000000u);
	}

	// ---------------------------------------------------------------------
	// Поле расстояний до ближайшего фриз/смерть-тайла.
	// Строится один раз при загрузке карты, дальше lookups O(1).
	// ---------------------------------------------------------------------
	void CTrainerEnv::BuildHazardField()
	{
		CCollision *pCollision = m_pGame->Collision();
		m_HazardWidth = pCollision->GetWidth();
		m_HazardHeight = pCollision->GetHeight();
		m_aHazardDist.assign(size_t(m_HazardWidth) * m_HazardHeight, 0x7FFF);

		std::vector<int> vQueue;
		vQueue.reserve(size_t(m_HazardWidth) * m_HazardHeight);

		for(int y = 0; y < m_HazardHeight; y++)
		{
			for(int x = 0; x < m_HazardWidth; x++)
			{
				const int Index = y * m_HazardWidth + x;
				const int Tile = pCollision->GetIndex(x, y);
				const int Front = pCollision->GetFrontIndex(x, y);
				if(IsHazardTile(Tile) || IsHazardTile(Front))
				{
					m_aHazardDist[Index] = 0;
					vQueue.push_back(Index);
				}
			}
		}

		// BFS по 4-соседям
		for(size_t Head = 0; Head < vQueue.size(); Head++)
		{
			const int Index = vQueue[Head];
			const int x = Index % m_HazardWidth;
			const int y = Index / m_HazardWidth;
			const int Dist = m_aHazardDist[Index];
			const int Neighbours[4][2] = {{x - 1, y}, {x + 1, y}, {x, y - 1}, {x, y + 1}};
			for(const auto &N : Neighbours)
			{
				if(N[0] < 0 || N[1] < 0 || N[0] >= m_HazardWidth || N[1] >= m_HazardHeight)
					continue;
				const int NIndex = N[1] * m_HazardWidth + N[0];
				if(m_aHazardDist[NIndex] > Dist + 1)
				{
					m_aHazardDist[NIndex] = int16_t(Dist + 1);
					vQueue.push_back(NIndex);
				}
			}
		}
	}

	int CTrainerEnv::HazardDistTile(int Tx, int Ty) const
	{
		if(Tx < 0 || Ty < 0 || Tx >= m_HazardWidth || Ty >= m_HazardHeight)
			return 16;
		const int Dist = m_aHazardDist[size_t(Ty) * m_HazardWidth + Tx];
		return std::min(int(Dist), 16);
	}

	int CTrainerEnv::HazardDistAt(vec2 Pos) const
	{
		const int Tx = int(std::floor(Pos.x / 32.0f));
		const int Ty = int(std::floor(Pos.y / 32.0f));
		return HazardDistTile(Tx, Ty);
	}

	// ---------------------------------------------------------------------
	// Спавн
	// ---------------------------------------------------------------------
	bool CTrainerEnv::IsBadSpawn(vec2 Pos) const
	{
		CCollision *pCollision = m_pGame->Collision();
		if(pCollision->CheckPoint(Pos))
			return true;

		const int Index = pCollision->GetPureMapIndex(Pos);
		if(IsHazardTile(pCollision->GetTileIndex(Index)) || IsHazardTile(pCollision->GetFrontTileIndex(Index)))
			return true;

		// Должна быть опора под ногами (в пределах ~56 px), иначе ти упадёт.
		bool HasGround = false;
		for(float Offset = 20.0f; Offset <= 56.0f; Offset += 12.0f)
		{
			if(pCollision->IsSolid(round_to_int(Pos.x), round_to_int(Pos.y + Offset)))
			{
				HasGround = true;
				break;
			}
		}
		return !HasGround;
	}

	vec2 CTrainerEnv::FindFallbackSpawn(int Agent) const
	{
		CCollision *pCollision = m_pGame->Collision();
		const int W = pCollision->GetWidth();
		const int H = pCollision->GetHeight();
		const vec2 Center(W * 16.0f, H * 16.0f);

		vec2 BestPos = Center;
		float BestScore = -1.0f;
		for(int y = 1; y < H - 1; y++)
		{
			for(int x = 1; x < W - 1; x++)
			{
				const vec2 Pos(x * 32.0f + 16.0f, y * 32.0f + 16.0f);
				if(IsBadSpawn(Pos))
					continue;
				// предпочитаем середину карты и держимся подальше от второго агента
				float Score = 1000.0f - distance(Pos, Center);
				if(Agent == 1 && m_aLastPos[0] != vec2(0, 0))
					Score += distance(Pos, m_aLastPos[0]) * 0.5f;
				if(Score > BestScore)
				{
					BestScore = Score;
					BestPos = Pos;
				}
			}
		}
		return BestPos;
	}

	vec2 CTrainerEnv::ChooseSpawn(int Agent, const vec2 *paTaken, int NumTaken) const
	{
		vec2 Base;
		if(!m_pGame->m_pController->CanSpawn(TEAM_GAME, &Base, Agent))
			Base = FindFallbackSpawn(Agent);

		if(IsBadSpawn(Base))
			Base = FindFallbackSpawn(Agent);

		// Пробуем сдвиги, чтобы не спавнить двоих в одной точке и не в опасности.
		const vec2 aOffsets[] = {
			vec2(0, 0), vec2(-32, 0), vec2(32, 0), vec2(-64, 0), vec2(64, 0),
			vec2(0, -32), vec2(0, 32), vec2(-32, -32), vec2(32, -32)};

		vec2 Best = Base;
		float BestScore = -1e9f;
		for(const vec2 &Offset : aOffsets)
		{
			vec2 Pos = Base + Offset;
			if(IsBadSpawn(Pos))
				continue;

			float MinDist = 1e9f;
			for(int i = 0; i < NumTaken; i++)
				MinDist = std::min(MinDist, distance(Pos, paTaken[i]));
			if(NumTaken == 0)
				MinDist = 1000.0f;

			// хотим быть подальше от второго агента, но не слишком далеко от базы
			float Score = std::min(MinDist, 256.0f) - distance(Offset, vec2(0, 0)) * 0.5f;
			if(Score > BestScore)
			{
				BestScore = Score;
				Best = Pos;
			}
		}

		// Небольшая рандомизация, чтобы не заучивать ровно одну позицию.
		if(m_Config.m_RandomSpawn)
		{
			for(int Attempt = 0; Attempt < 4; Attempt++)
			{
				vec2 Candidate = Best + vec2((NextFloat() - 0.5f) * 64.0f, 0.0f);
				if(!IsBadSpawn(Candidate))
				{
					bool TooClose = false;
					for(int i = 0; i < NumTaken; i++)
						if(distance(Candidate, paTaken[i]) < 48.0f)
							TooClose = true;
					if(!TooClose)
					{
						Best = Candidate;
						break;
					}
				}
			}
		}
		return Best;
	}

	// ---------------------------------------------------------------------
	// Сброс эпизода
	// ---------------------------------------------------------------------
	void CTrainerEnv::Reset()
	{
		if(m_pGame == nullptr)
			return;

		m_EpisodeIndex++;
		m_EpisodeTicks = 0;
		m_Done = false;

		// Убираем старых персонажей и всё, что они создали.
		for(int i = 0; i < NUM_AGENTS; i++)
		{
			if(m_apPlayers[i] != nullptr)
				m_apPlayers[i]->KillCharacter(WEAPON_GAME, false);
		}
		for(int i = 0; i < NUM_AGENTS; i++)
			m_pGame->m_World.RemoveEntitiesFromPlayer(i);

		// Спавним по очереди: второй учитывает позицию первого.
		vec2 aPos[NUM_AGENTS];
		int NumSpawned = 0;
		for(int i = 0; i < NUM_AGENTS; i++)
		{
			aPos[i] = ChooseSpawn(i, aPos, NumSpawned);
			m_apPlayers[i]->ForceSpawn(aPos[i]);
			NumSpawned++;
		}

		for(int i = 0; i < NUM_AGENTS; i++)
		{
			mem_zero(&m_pGame->m_aLastPlayerInput[i], sizeof(CNetObj_PlayerInput));
			m_pGame->m_aPlayerHasInput[i] = true;
			m_aLastPos[i] = aPos[i];
			m_aLastOppPos[i] = aPos[1 - i];
		}

		UpdateObservations();
		AiHits_Take(0);
		AiHits_Take(1);
		for(int i = 0; i < NUM_AGENTS; i++)
		{
			m_aPrevPotential[i] = ShapingPotential(i);
			m_aPrevDanger[i] = DangerPotential(i);
			m_aEpisodeHits[i] = 0;
			m_aHookAttempt[i] = 0;
			m_aFireAttempt[i] = 0;
			m_aFrozenTicks[i] = 0.0f;
		}

		if(m_Config.m_Verbose)
		{
			log_info("trainer", "эпизод %d: спавн (%.0f,%.0f) опасность %d | (%.0f,%.0f) опасность %d",
				m_EpisodeIndex,
				aPos[0].x, aPos[0].y, HazardDistAt(aPos[0]),
				aPos[1].x, aPos[1].y, HazardDistAt(aPos[1]));
		}
	}

	// ---------------------------------------------------------------------
	// Ввод
	// ---------------------------------------------------------------------
	void CTrainerEnv::BuildInput(int Agent, const int *pAction, int TickInDecision, CNetObj_PlayerInput *pOut) const
	{
		mem_zero(pOut, sizeof(*pOut));

		const int Move = pAction[ACTION_MOVE];
		pOut->m_Direction = Move == 1 ? -1 : (Move == 2 ? 1 : 0);

		pOut->m_Jump = pAction[ACTION_JUMP] != 0 ? 1 : 0;
		pOut->m_Hook = pAction[ACTION_HOOK] != 0 ? 1 : 0;

		// "Тап" огня: на первом тике решения нажимаем, дальше отпускаем.
		// Так молоток бьёт ровно один раз за решение, а не залипает.
		pOut->m_Fire = (pAction[ACTION_FIRE] != 0 && TickInDecision == 0) ? 1 : 0;

		const int Aim = std::clamp(pAction[ACTION_AIM], 0, 35);
		const float Angle = Aim * (2.0f * pi / 36.0f);
		pOut->m_TargetX = round_to_int(std::cos(Angle) * 256.0f);
		pOut->m_TargetY = round_to_int(std::sin(Angle) * 256.0f);
		if(pOut->m_TargetX == 0 && pOut->m_TargetY == 0)
			pOut->m_TargetY = -1;

		// 0 = молоток (главный инструмент сумо), 1 = пистолет.
		// Без этого голова оружия не могла переключиться с пистолета на спавне.
		pOut->m_WantedWeapon = pAction[ACTION_WEAPON] == 0 ? 1 : 2;
	}

	// ---------------------------------------------------------------------
	// Терминальные состояния
	// ---------------------------------------------------------------------
	bool CTrainerEnv::IsTerminal(int Agent) const
	{
		CCharacter *pChr = m_apPlayers[Agent] != nullptr ? m_apPlayers[Agent]->GetCharacter() : nullptr;
		if(pChr == nullptr)
			return true; // умер или был удалён
		// Заморожен — победа сразу (grace 0), либо после окна m_FreezeGraceTicks,
		// в котором его ещё можно скинуть в смерть и получить m_KillBonus.
		if(m_Config.m_FreezeGraceTicks <= 0)
		{
			if(pChr->m_FreezeTime > 0)
				return true;
		}
		else if(m_aFrozenTicks[Agent] >= float(m_Config.m_FreezeGraceTicks))
		{
			return true;
		}
		const CCharacterCore *pCore = pChr->Core();
		return pCore->m_DeepFrozen || pCore->m_LiveFrozen;
	}

	float CTrainerEnv::ShapingPotential(int Agent)
	{
		const vec2 Self = m_aLastPos[Agent];
		const vec2 Opp = m_aLastPos[1 - Agent];

		// 1) близость к противнику — учит идти в контакт;
		const float Dist = distance(Self, Opp);
		const float PhiDist = std::max(0.0f, 1.0f - Dist / 512.0f);

		// 2) близость противника к фризу — учит толкать его к краю.
		const int OppHazard = HazardDistAt(Opp);
		const float PhiHazard = std::max(0.0f, 1.0f - OppHazard / 8.0f);

		return 0.5f * PhiDist + 0.5f * PhiHazard;
	}

	// Штраф за близость к опасности (фриз/смерть) под ногами.
	// Потенциал: чем ближе край, тем отрицательнее; обрыв в 3+ тайлах = 0.
	float CTrainerEnv::DangerPotential(int Agent)
	{
		const int Hazard = HazardDistAt(m_aLastPos[Agent]);
		const float Closeness = std::max(0.0f, (3.0f - float(Hazard)) / 3.0f);
		return -m_Config.m_DangerWeight * Closeness;
	}

	// ---------------------------------------------------------------------
	// Шаг среды
	// ---------------------------------------------------------------------
	void CTrainerEnv::Step(const int pActions[NUM_AGENTS][NUM_ACTION_HEADS], SStepInfo *pInfo)
	{
		*pInfo = SStepInfo();
		if(m_Done)
			Reset();

		bool Done = false;
		bool Timeout = false;
		int Winner = -1;
		float aReward[NUM_AGENTS] = {0.0f, 0.0f};

		// Крошечный штраф за нажатия: отучает спамить хук в землю и «стрелять
		// просто так». Мизерный, чтобы полезный хук всё равно окупался.
		if(m_Config.m_ActionCost > 0.0f)
		{
			for(int i = 0; i < NUM_AGENTS; i++)
			{
				if(pActions[i][ACTION_HOOK])
					aReward[i] -= m_Config.m_ActionCost;
				if(pActions[i][ACTION_FIRE])
					aReward[i] -= m_Config.m_ActionCost;
			}
		}
		int Ticks = 0;
		int aStepHits[NUM_AGENTS] = {0, 0};

		for(int t = 0; t < m_Config.m_FrameSkip && !Done; t++)
		{
			// Запоминаем попытки хука/выстрела, чтобы штрафовать только промахи,
			// а не сам факт нажатия.
			for(int i = 0; i < NUM_AGENTS; i++)
			{
				CCharacter *pChr = m_apPlayers[i]->GetCharacter();
				if(pChr == nullptr)
				{
					m_aHookAttempt[i] = 0;
					m_aFireAttempt[i] = 0;
					continue;
				}
				if(pActions[i][ACTION_HOOK] && m_aHookAttempt[i] == 0 && pChr->Core()->m_HookState != HOOK_GRABBED)
					m_aHookAttempt[i] = 30;
				if(pActions[i][ACTION_FIRE] && m_aFireAttempt[i] == 0)
					m_aFireAttempt[i] = 20;
			}

			CNetObj_PlayerInput aInput[NUM_AGENTS];
			for(int i = 0; i < NUM_AGENTS; i++)
			{
				BuildInput(i, pActions[i], t, &aInput[i]);
				// Мёртвому персонажу ввод не нужен.
				if(m_apPlayers[i]->GetCharacter() == nullptr)
					mem_zero(&aInput[i], sizeof(aInput[i]));
			}

			for(int i = 0; i < NUM_AGENTS; i++)
				m_pGame->OnClientPredictedEarlyInput(i, &aInput[i]);

			// Полный путь ввода, как у живого клиента. Именно в OnDirectInput
			// сервер вызывает HandleWeaponSwitch() и FireWeapon(); без него
			// оружие не переключалось и молоток не бил вообще — огонь был
			// мёртвой кнопкой и в обучении, и на сервере.
			for(int i = 0; i < NUM_AGENTS; i++)
				m_pGame->OnClientDirectInput(i, &aInput[i]);

			m_pServer->TrainingAdvanceTick();

			for(int i = 0; i < NUM_AGENTS; i++)
				m_pGame->OnClientPredictedInput(i, &aInput[i]);

			m_pGame->OnTick();
			m_EpisodeTicks++;
			Ticks++;

			// Обновляем позиции для shaping и наблюдений.
			for(int i = 0; i < NUM_AGENTS; i++)
			{
				CCharacter *pChr = m_apPlayers[i]->GetCharacter();
				if(pChr != nullptr)
				{
					m_aLastPos[i] = pChr->m_Pos;
					// Сколько тиков подряд ти заморожен: даёт окно на добивание.
					if(pChr->m_FreezeTime > 0)
						m_aFrozenTicks[i] += 1.0f;
					else
						m_aFrozenTicks[i] = 0.0f;
				}
			}

			// Попадания и промахи считаем каждый тик: штрафуем именно промах,
			// а не нажатие. Хук — если за 30 тиков не зацепился за игрока/блок;
			// выстрел/удар — если за 20 тиков не нанёс урона.
			for(int i = 0; i < NUM_AGENTS; i++)
			{
				CCharacter *pChr = m_apPlayers[i]->GetCharacter();
				if(pChr == nullptr)
					continue;
				const CCharacterCore *pCore = pChr->Core();
				const int Hits = AiHits_Take(i);
				aStepHits[i] += Hits;
				if(Hits > 0)
				{
					m_aFireAttempt[i] = 0;
					if(m_aEpisodeHits[i] < m_Config.m_MaxHitRewards)
					{
						const int Paid = std::min(Hits, m_Config.m_MaxHitRewards - m_aEpisodeHits[i]);
						aReward[i] += m_Config.m_HitReward * float(Paid);
						m_aEpisodeHits[i] += Paid;
					}
				}
				if(m_aFireAttempt[i] > 0)
				{
					if(--m_aFireAttempt[i] <= 0)
					{
						aReward[i] -= m_Config.m_FireMissPenalty;
						m_aFireAttempt[i] = 0;
					}
				}
				if(m_aHookAttempt[i] > 0)
				{
					const int Events = pCore->m_TriggeredEvents;
					if(Events & (COREEVENT_HOOK_ATTACH_PLAYER | COREEVENT_HOOK_ATTACH_GROUND))
						m_aHookAttempt[i] = 0;
					else if(Events & (COREEVENT_HOOK_HIT_NOHOOK | COREEVENT_HOOK_RETRACT))
					{
						aReward[i] -= m_Config.m_HookMissPenalty;
						m_aHookAttempt[i] = 0;
					}
					else if(--m_aHookAttempt[i] <= 0)
					{
						aReward[i] -= m_Config.m_HookMissPenalty;
						m_aHookAttempt[i] = 0;
					}
				}
			}

			if(m_Config.m_Shaping > 0.0f)
			{
				for(int i = 0; i < NUM_AGENTS; i++)
				{
					const float NewPotential = ShapingPotential(i);
					aReward[i] += m_Config.m_Shaping * (SHAPING_GAMMA * NewPotential - m_aPrevPotential[i]);
					m_aPrevPotential[i] = NewPotential;
				}
			}

			// Штраф за опасность под собой: учит не сваливаться в фриз/смерть.
			if(m_Config.m_DangerWeight > 0.0f)
			{
				for(int i = 0; i < NUM_AGENTS; i++)
				{
					const float NewDanger = DangerPotential(i);
					aReward[i] += SHAPING_GAMMA * NewDanger - m_aPrevDanger[i];
					m_aPrevDanger[i] = NewDanger;
				}
			}

			// Приманка: соперник разогнался рядом с опасной зоной — поощряем.
			// Считается по текущему кадру (без симуляций и контрфактиков),
			// поэтому ничего не стоит по скорости. Учит не только толкать,
			// но и «подставлять под его же скорость».
			if(m_Config.m_OvercommitReward > 0.0f)
			{
				for(int i = 0; i < NUM_AGENTS; i++)
				{
					CCharacter *pOpp = m_apPlayers[1 - i] != nullptr ? m_apPlayers[1 - i]->GetCharacter() : nullptr;
					if(pOpp == nullptr)
						continue;
					const int HazDist = HazardDistAt(pOpp->m_Pos);
					if(HazDist > 8)
						continue;
					const float Speed = length(pOpp->Core()->m_Vel);
					if(Speed < 250.0f)
						continue;
					const float Closeness = 1.0f - float(HazDist) / 8.0f;
					aReward[i] += m_Config.m_OvercommitReward * Closeness * std::min(Speed / 1000.0f, 1.0f);
				}
			}

			// Крюк на противнике: поощряем хук, иначе стимула им пользоваться нет.
			if(m_Config.m_HookReward > 0.0f)
			{
				for(int i = 0; i < NUM_AGENTS; i++)
				{
					CCharacter *pChr = m_apPlayers[i]->GetCharacter();
					if(pChr != nullptr && pChr->Core()->HookedPlayer() == (1 - i))
						aReward[i] += m_Config.m_HookReward;
				}
			}

			// Штраф за время: стоять в центре и тянуть до таймаута невыгодно.
			if(m_Config.m_TimePenalty > 0.0f)
			{
				aReward[0] -= m_Config.m_TimePenalty;
				aReward[1] -= m_Config.m_TimePenalty;
			}

			const bool aTerm[NUM_AGENTS] = {IsTerminal(0), IsTerminal(1)};
			if(aTerm[0] || aTerm[1])
			{
				Done = true;
				if(aTerm[0] && aTerm[1])
					Winner = -1;
				else if(aTerm[0])
					Winner = 1;
				else
					Winner = 0;
			}
			else if(m_EpisodeTicks >= m_Config.m_MaxEpisodeTicks)
			{
				Done = true;
				Timeout = true;
				Winner = -1;
			}
		}

		// Победа +2, поражение -1, таймаут -1.5 обоим:
		// пересиживать бой невыгоднее, чем рискнуть.
		if(Winner >= 0)
		{
			aReward[Winner] += m_Config.m_WinReward;
			aReward[1 - Winner] -= m_Config.m_LosePenalty;

			// Добил до смерти, а не просто заморозил — доплата.
			if(m_Config.m_KillBonus > 0.0f)
			{
				CCharacter *pLoser = m_apPlayers[1 - Winner] != nullptr ? m_apPlayers[1 - Winner]->GetCharacter() : nullptr;
				const bool Dead = pLoser == nullptr || pLoser->Core()->m_DeepFrozen || pLoser->Core()->m_LiveFrozen;
				if(Dead)
					aReward[Winner] += m_Config.m_KillBonus;
			}
		}
		else if(Timeout)
		{
			aReward[0] -= m_Config.m_TimeoutPenalty;
			aReward[1] -= m_Config.m_TimeoutPenalty;
		}

		if(Done)
		{
			if(Winner >= 0)
				m_aWins[Winner]++;
			if(Timeout)
				m_Timeouts++;
			m_Done = true;
		}

		for(int i = 0; i < NUM_AGENTS; i++)
			pInfo->m_aHits[i] = aStepHits[i];

		pInfo->m_Done = Done;
		pInfo->m_Timeout = Timeout;
		pInfo->m_Winner = Winner;
		pInfo->m_aReward[0] = aReward[0];
		pInfo->m_aReward[1] = aReward[1];
		pInfo->m_Ticks = Ticks;
		pInfo->m_EpisodeTicks = m_EpisodeTicks;
		pInfo->m_EpisodeIndex = m_EpisodeIndex;

		// Авто-ресет: возвращаем уже наблюдения нового эпизода.
		if(Done)
			Reset();
		else
			UpdateObservations();
	}

	// ---------------------------------------------------------------------
	// Наблюдения
	// ---------------------------------------------------------------------
	void CTrainerEnv::UpdateObservations()
	{
		CCollision *pCollision = m_pGame->Collision();

		// Сначала позиции обоих (для сетки оппонента).
		vec2 aPos[NUM_AGENTS];
		for(int i = 0; i < NUM_AGENTS; i++)
		{
			CCharacter *pChr = m_apPlayers[i] != nullptr ? m_apPlayers[i]->GetCharacter() : nullptr;
			if(pChr != nullptr)
			{
				aPos[i] = pChr->m_Pos;
				m_aLastPos[i] = aPos[i];
			}
			else
			{
				aPos[i] = m_aLastPos[i];
			}
		}

		const int OppTile[2][2] = {
			{int(std::floor(aPos[1].x / 32.0f)), int(std::floor(aPos[1].y / 32.0f))},
			{int(std::floor(aPos[0].x / 32.0f)), int(std::floor(aPos[0].y / 32.0f))}};

		for(int i = 0; i < NUM_AGENTS; i++)
		{
			const int Opp = 1 - i;
			CPlayer *pPlayer = m_apPlayers[i];
			CCharacter *pChr = pPlayer != nullptr ? pPlayer->GetCharacter() : nullptr;
			CCharacter *pOpp = m_apPlayers[Opp] != nullptr ? m_apPlayers[Opp]->GetCharacter() : nullptr;

			SObservation &Obs = m_aObs[i];
			mem_zero(&Obs, sizeof(Obs));

			const vec2 Pos = aPos[i];
			const vec2 OppPos = aPos[Opp];

			// --- скалярные признаки ---
			Obs.m_aScalars[SCALAR_ALIVE] = pChr != nullptr ? 1.0f : 0.0f;
			Obs.m_aScalars[SCALAR_OPP_ALIVE] = pOpp != nullptr ? 1.0f : 0.0f;

			if(pChr != nullptr)
			{
				const CCharacterCore *pCore = pChr->Core();
				Obs.m_aScalars[SCALAR_VEL_X] = pCore->m_Vel.x / 1000.0f;
				Obs.m_aScalars[SCALAR_VEL_Y] = pCore->m_Vel.y / 1000.0f;
				Obs.m_aScalars[SCALAR_GROUNDED] = pChr->IsGrounded() ? 1.0f : 0.0f;
				Obs.m_aScalars[SCALAR_JUMPS] = pCore->m_Jumps / 2.0f;
				Obs.m_aScalars[SCALAR_HOOK_STATE] = pCore->m_HookState / 5.0f;
				Obs.m_aScalars[SCALAR_HOOK_LEN] = std::min(distance(pCore->m_HookPos, Pos), 300.0f) / 300.0f;
				Obs.m_aScalars[SCALAR_FREEZE_TIME] = pChr->m_FreezeTime / 150.0f;
				Obs.m_aScalars[SCALAR_DEEP_FROZEN] = pCore->m_DeepFrozen ? 1.0f : 0.0f;
				Obs.m_aScalars[SCALAR_LIVE_FROZEN] = pCore->m_LiveFrozen ? 1.0f : 0.0f;
				Obs.m_aScalars[SCALAR_IN_FREEZE_TILE] = pCore->m_IsInFreeze ? 1.0f : 0.0f;
				Obs.m_aScalars[SCALAR_ACTIVE_WEAPON] = pCore->m_ActiveWeapon / 5.0f;
				const int Ammo = pChr->GetWeaponAmmo(pChr->GetActiveWeapon());
				Obs.m_aScalars[SCALAR_RELOAD] = Ammo < 0 ? 1.0f : float(std::min(Ammo, 50)) / 50.0f;
				Obs.m_aScalars[SCALAR_HOOK_ATTACHED_OPP] = pCore->HookedPlayer() == Opp ? 1.0f : 0.0f;
				Obs.m_aScalars[SCALAR_DIRECTION] = float(pCore->m_Direction);
				Obs.m_aScalars[SCALAR_SELF_TILE_FREEZE] = IsHazardTile(pCollision->GetTileIndex(pCollision->GetPureMapIndex(Pos))) ? 1.0f : 0.0f;
			}

			if(pOpp != nullptr)
			{
				const CCharacterCore *pOppCore = pOpp->Core();
				Obs.m_aScalars[SCALAR_OPP_VEL_X] = pOppCore->m_Vel.x / 1000.0f;
				Obs.m_aScalars[SCALAR_OPP_VEL_Y] = pOppCore->m_Vel.y / 1000.0f;
				Obs.m_aScalars[SCALAR_OPP_GROUNDED] = pOpp->IsGrounded() ? 1.0f : 0.0f;
				Obs.m_aScalars[SCALAR_OPP_JUMPS] = pOppCore->m_Jumps / 2.0f;
				Obs.m_aScalars[SCALAR_OPP_FREEZE_TIME] = pOpp->m_FreezeTime / 150.0f;
				Obs.m_aScalars[SCALAR_OPP_DEEP_FROZEN] = pOppCore->m_DeepFrozen ? 1.0f : 0.0f;
				Obs.m_aScalars[SCALAR_OPP_LIVE_FROZEN] = pOppCore->m_LiveFrozen ? 1.0f : 0.0f;
				Obs.m_aScalars[SCALAR_OPP_TILE_FREEZE] = IsHazardTile(pCollision->GetTileIndex(pCollision->GetPureMapIndex(OppPos))) ? 1.0f : 0.0f;
			}

			const vec2 Rel = OppPos - Pos;
			Obs.m_aScalars[SCALAR_OPP_DX] = Rel.x / 512.0f;
			Obs.m_aScalars[SCALAR_OPP_DY] = Rel.y / 512.0f;
			const float Dist = distance(Pos, OppPos);
			Obs.m_aScalars[SCALAR_DIST] = Dist / 512.0f;
			const float Angle = std::atan2(Rel.y, Rel.x);
			Obs.m_aScalars[SCALAR_ANGLE_SIN] = std::sin(Angle);
			Obs.m_aScalars[SCALAR_ANGLE_COS] = std::cos(Angle);
			Obs.m_aScalars[SCALAR_EPISODE_T] = float(m_EpisodeTicks) / float(m_Config.m_MaxEpisodeTicks);
			Obs.m_aScalars[SCALAR_HAZARD_DIST_SELF] = HazardDistAt(Pos) / 16.0f;
			Obs.m_aScalars[SCALAR_HAZARD_DIST_OPP] = HazardDistAt(OppPos) / 16.0f;
			Obs.m_aScalars[SCALAR_SELF_X] = Pos.x / 1000.0f;
			Obs.m_aScalars[SCALAR_SELF_Y] = Pos.y / 1000.0f;

			// --- локальная сетка тайлов ---
			const int Cx = int(std::floor(Pos.x / 32.0f));
			const int Cy = int(std::floor(Pos.y / 32.0f));
			const int W = pCollision->GetWidth();
			const int H = pCollision->GetHeight();

			for(int gy = 0; gy < GRID_SIZE; gy++)
			{
				for(int gx = 0; gx < GRID_SIZE; gx++)
				{
					const int Tx = Cx + gx - GRID_RADIUS;
					const int Ty = Cy + gy - GRID_RADIUS;
					unsigned char Bits = 0;

					if(Tx < 0 || Ty < 0 || Tx >= W || Ty >= H)
					{
						Bits = GRIDBIT_SOLID;
					}
					else
					{
						const int Tile = pCollision->GetIndex(Tx, Ty);
						const int Front = pCollision->GetFrontIndex(Tx, Ty);
						if(Tile == TILE_SOLID)
							Bits |= GRIDBIT_SOLID;
						else if(Tile == TILE_NOHOOK)
							Bits |= GRIDBIT_SOLID | GRIDBIT_NOHOOK;
						if(IsHazardTile(Tile))
						{
							if(Tile == TILE_DEATH)
								Bits |= GRIDBIT_DEATH;
							else if(Tile == TILE_DFREEZE)
								Bits |= GRIDBIT_DEEP_FREEZE;
							else if(Tile == TILE_LFREEZE)
								Bits |= GRIDBIT_LIVE_FREEZE;
							else
								Bits |= GRIDBIT_FREEZE;
						}
						if(Front == TILE_FREEZE)
							Bits |= GRIDBIT_FREEZE;
						else if(Front == TILE_DEATH)
							Bits |= GRIDBIT_DEATH;
						if(Tile == TILE_UNFREEZE || Front == TILE_UNFREEZE)
							Bits |= GRIDBIT_UNFREEZE;
					}

					if(Tx == OppTile[i][0] && Ty == OppTile[i][1])
						Bits |= GRIDBIT_OPPONENT;

					Obs.m_aGrid[gy * GRID_SIZE + gx] = Bits;
				}
			}
		}
	}
}
