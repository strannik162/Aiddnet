/* (c) DDNet AI Sumo Trainer. Среда обучения: один мозг управляет двумя ти.
   Файл описывает пространства наблюдений/действий и класс CTrainerEnv. */
#ifndef GAME_TRAINING_TRAINER_ENV_H
#define GAME_TRAINING_TRAINER_ENV_H

#include <base/types.h>
#include <base/vmath.h>

#include <vector>

class CCollision;
class CCharacter;
class CGameContext;
class CPlayer;
class CServer;
struct CNetObj_PlayerInput;

namespace Trainer
{
	enum
	{
		// Сколько персонажей одновременно управляет один мозг.
		NUM_AGENTS = 2,

		// Локальная сетка тайлов вокруг ти: (2*R+1)^2 клеток, 32 px на клетку.
		// R=15 — видно ±15 тайлов (±480 px), вся арена сумо целиком.
		GRID_RADIUS = 15,
		GRID_SIZE = GRID_RADIUS * 2 + 1,
		GRID_CELLS = GRID_SIZE * GRID_SIZE,

		// Скалярные признаки (скорости, флаги, дистанции).
		NUM_SCALARS = 36,

		// Мультидискретное пространство действий: 6 независимых "голов".
		NUM_ACTION_HEADS = 6,
	};

	enum EActionHead
	{
		ACTION_MOVE = 0, // 0 стоять, 1 влево, 2 вправо
		ACTION_JUMP = 1, // 0/1
		ACTION_HOOK = 2, // 0/1
		ACTION_FIRE = 3, // 0/1, "тап" на первом тике решения
		ACTION_AIM = 4, // 8 направлений прицела
		ACTION_WEAPON = 5, // 0 не менять, 1..5 молоток/пистолет/дробовик/граната/лазер
	};

	// Размер каждой головы действий (для Python-тренера).
	extern const int g_aActionSizes[NUM_ACTION_HEADS];

	enum EScalar
	{
		SCALAR_VEL_X = 0,
		SCALAR_VEL_Y = 1,
		SCALAR_GROUNDED = 2,
		SCALAR_JUMPS = 3,
		SCALAR_HOOK_STATE = 4,
		SCALAR_HOOK_LEN = 5,
		SCALAR_FREEZE_TIME = 6,
		SCALAR_DEEP_FROZEN = 7,
		SCALAR_LIVE_FROZEN = 8,
		SCALAR_IN_FREEZE_TILE = 9,
		SCALAR_ALIVE = 10,
		SCALAR_ACTIVE_WEAPON = 11,
		SCALAR_RELOAD = 12,
		SCALAR_OPP_DX = 13,
		SCALAR_OPP_DY = 14,
		SCALAR_OPP_VEL_X = 15,
		SCALAR_OPP_VEL_Y = 16,
		SCALAR_OPP_GROUNDED = 17,
		SCALAR_OPP_JUMPS = 18,
		SCALAR_OPP_FREEZE_TIME = 19,
		SCALAR_OPP_DEEP_FROZEN = 20,
		SCALAR_OPP_LIVE_FROZEN = 21,
		SCALAR_OPP_ALIVE = 22,
		SCALAR_DIST = 23,
		SCALAR_ANGLE_SIN = 24,
		SCALAR_ANGLE_COS = 25,
		SCALAR_EPISODE_T = 26,
		SCALAR_HOOK_ATTACHED_OPP = 27,
		SCALAR_DIRECTION = 28,
		SCALAR_HAZARD_DIST_SELF = 29,
		SCALAR_HAZARD_DIST_OPP = 30,
		SCALAR_SELF_TILE_FREEZE = 31,
		SCALAR_OPP_TILE_FREEZE = 32,
		SCALAR_SELF_X = 33,
		SCALAR_SELF_Y = 34,
		SCALAR_RESERVED = 35,
	};

	enum EGridBit
	{
		GRIDBIT_SOLID = 1 << 0,
		GRIDBIT_NOHOOK = 1 << 1,
		GRIDBIT_FREEZE = 1 << 2,
		GRIDBIT_DEATH = 1 << 3,
		GRIDBIT_DEEP_FREEZE = 1 << 4,
		GRIDBIT_UNFREEZE = 1 << 5,
		GRIDBIT_OPPONENT = 1 << 6,
		GRIDBIT_LIVE_FREEZE = 1 << 7,
	};

	struct SObservation
	{
		float m_aScalars[NUM_SCALARS];
		unsigned char m_aGrid[GRID_CELLS];
	};

	struct SConfig
	{
		int m_FrameSkip = 2; // сколько тиков симуляции на одно решение
		int m_MaxEpisodeTicks = 500; // 10 секунд при 50 тиках/с
		float m_Shaping = 1.0f; // масштаб вспомогательной награды (0 = только победа)
		float m_LosePenalty = 1.0f; // штраф за проигрыш (фриз/смерть)
		float m_WinReward = 2.0f; // награда за победу (агрессия должна быть выгодной)
		float m_TimeoutPenalty = 1.5f; // штраф обоим за таймаут (нельзя пересидеть)
		float m_HitReward = 0.08f; // награда за попадание по противнику
		float m_DangerWeight = 0.2f; // штраф за близость к фризу/смерти
		int m_MaxHitRewards = 15; // сколько попаданий за эпизод оплачивать
		float m_HookReward = 0.0015f; // награда за тик, пока крюк на противнике
		float m_TimePenalty = 0.0005f; // небольшой штраф за каждый тик
		int m_FreezeGraceTicks = 0; // 0 = мгновенная победа при фризе (так бот стабильнее закрывает бои)
		float m_KillBonus = 1.0f; // доплата за смерть соперника, а не просто заморозку
		float m_OvercommitReward = 0.0008f; // награда за «соперник разогнался у опасной зоны»
		float m_ActionCost = 0.0003f; // штраф за нажатие хука/огня (анти-спам)
		float m_HookMissPenalty = 0.0f; // штраф за промах хуком (не зацепился ни за игрока, ни за блок)
		float m_FireMissPenalty = 0.0f; // штраф за выстрел/удар мимо противника
		bool m_RandomSpawn = true; // немного рандомизировать точки спавна
		bool m_Verbose = false; // печатать спавны и итоги эпизодов
		unsigned m_Seed = 1;
	};

	struct SStepInfo
	{
		bool m_Done = false;
		bool m_Timeout = false;
		int m_Winner = -1; // -1 ничья/таймаут, иначе индекс победителя
		float m_aReward[NUM_AGENTS] = {0.0f, 0.0f};
		int m_aHits[NUM_AGENTS] = {0, 0}; // попадания по противнику за этот шаг
		int m_Ticks = 0; // сколько тиков симуляции прошло в этом шаге
		int m_EpisodeTicks = 0;
		int m_EpisodeIndex = 0;
	};

	class CTrainerEnv
	{
	public:
		CTrainerEnv();
		~CTrainerEnv();

		bool Init(CServer *pServer, const SConfig &Config);
		void Reset();
		void Step(const int pActions[NUM_AGENTS][NUM_ACTION_HEADS], SStepInfo *pInfo);

		const SObservation &Observation(int Agent) const { return m_aObs[Agent]; }
		const SConfig &Config() const { return m_Config; }
		const char *MapName() const { return m_aMapName; }
		int EpisodeIndex() const { return m_EpisodeIndex; }
		int EpisodeTicks() const { return m_EpisodeTicks; }

		// Сколько эпизодов закончилось победой/поражением/таймаутом.
		int Wins(int Agent) const { return m_aWins[Agent]; }
		int Timeouts() const { return m_Timeouts; }

	private:
		void BuildInput(int Agent, const int *pAction, int TickInDecision, CNetObj_PlayerInput *pOut) const;
		void UpdateObservations();
		void BuildHazardField();
		bool IsTerminal(int Agent) const;
		vec2 ChooseSpawn(int Agent, const vec2 *paTaken, int NumTaken) const;
		bool IsBadSpawn(vec2 Pos) const;
		vec2 FindFallbackSpawn(int Agent) const;
		int HazardDistAt(vec2 Pos) const;
		int HazardDistTile(int Tx, int Ty) const;
		float NextFloat() const;
		float ShapingPotential(int Agent);
		float DangerPotential(int Agent);

		CServer *m_pServer = nullptr;
		CGameContext *m_pGame = nullptr;
		CPlayer *m_apPlayers[NUM_AGENTS] = {nullptr, nullptr};

		SConfig m_Config;
		SObservation m_aObs[NUM_AGENTS];
		vec2 m_aLastPos[NUM_AGENTS] = {vec2(0, 0), vec2(0, 0)};
		vec2 m_aLastOppPos[NUM_AGENTS] = {vec2(0, 0), vec2(0, 0)};

		int m_EpisodeTicks = 0;
		float m_aFrozenTicks[NUM_AGENTS] = {0.0f, 0.0f}; // тиков подряд в фризе
		int m_EpisodeIndex = 0;
		bool m_Done = false;
		int m_aWins[NUM_AGENTS] = {0, 0};
		int m_Timeouts = 0;

		// Предыдущее значение shaping-потенциала для каждого агента.
		float m_aPrevPotential[NUM_AGENTS] = {0.0f, 0.0f};
		// Предыдущее значение «danger»-потенциала (штраф за край).
		float m_aPrevDanger[NUM_AGENTS] = {0.0f, 0.0f};
		int m_aEpisodeHits[NUM_AGENTS] = {0, 0};
		int m_aHookAttempt[NUM_AGENTS] = {0, 0}; // тиков до признания промаха хуком
		int m_aFireAttempt[NUM_AGENTS] = {0, 0}; // тиков до признания промаха выстрелом

		// Поле расстояний (в тайлах) до ближайшего фриз/смерть-тайла.
		std::vector<int16_t> m_aHazardDist;
		int m_HazardWidth = 0;
		int m_HazardHeight = 0;

		char m_aMapName[64] = {0};
		mutable unsigned m_RngState = 1;
	};
}

#endif
