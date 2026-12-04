#ifndef GAME_TRAINING_TRAINER_PROTOCOL_H
#define GAME_TRAINING_TRAINER_PROTOCOL_H

#include "trainer_env.h"

// Простой бинарный протокол тренер(процесс) <-> Python.
// Все целые и float — little-endian, 4 байта (x86/ARM64 сборки DDNet).
//
// Каждое сообщение: SMsgHeader { magic, type, size } + payload размером size.
namespace Trainer
{
	enum
	{
		PROTOCOL_MAGIC = 0x4E525454, // 'TTRN'
		PROTOCOL_VERSION = 1,

		MSG_HELLO = 1, // тренер -> Python, один раз после подключения
		MSG_STEP = 2, // тренер -> Python, результат шага
		MSG_ACTIONS = 3, // Python -> тренер
		MSG_RESET = 4, // Python -> тренер (принудительный ресет)
		MSG_QUIT = 5, // Python -> тренер, завершение
	};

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
		int m_aHeadSizes[NUM_ACTION_HEADS];
		int m_NumScalars;
		int m_GridCells;
		int m_FrameSkip;
		int m_MaxEpisodeTicks;
		char m_aMapName[64];
	};

	struct SStepMessage
	{
		int m_Done;
		int m_Timeout;
		int m_Winner;
		int m_EpisodeTicks;
		int m_EpisodeIndex;
		int m_Ticks;
		float m_aReward[NUM_AGENTS];
	};
}

#endif
