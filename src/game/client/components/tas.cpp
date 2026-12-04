/* TAS Tools implementation for DDNet */
#include "tas.h"

#include <base/math.h>
#include <base/time.h>

#include <engine/client.h>
#include <engine/graphics.h>
#include <engine/shared/config.h>

#include <game/client/gameclient.h>

constexpr int CTasTools::SPEED_TPS_PRESETS[];
constexpr int CTasTools::REWIND_SPEED_PRESETS[];

CTasTools::CTasTools()
{
	m_Paused = false;
	m_Rewinding = false;
	m_SpeedFactor = 1.0f;
	m_TicksPerSecond = 50; // default DDNet tick speed
	m_SpeedPercent = 100;
	m_RewindSpeedPercent = 100;
	m_RewindPos = 0;
	m_RewindAccum = 0.0f;
	m_LastUpdateTime = 0;
	m_PauseIntraTick = 0.0f;
	m_PauseTick = 0;
}

void CTasTools::OnInit()
{
	m_LastUpdateTime = time_get();
}

void CTasTools::OnReset()
{
	m_Paused = false;
	m_Rewinding = false;
	m_SpeedFactor = 1.0f;
	m_TicksPerSecond = 50;
	m_SpeedPercent = 100;
	m_RewindSpeedPercent = 100;
	m_vHistory.clear();
	m_RewindPos = 0;
	m_RewindAccum = 0.0f;
	m_PauseIntraTick = 0.0f;
	m_PauseTick = 0;
}

void CTasTools::OnRender()
{
	if(Client()->State() != IClient::STATE_ONLINE)
		return;

	// Record snapshots when not paused and not rewinding
	if(!m_Paused && !m_Rewinding)
	{
		RecordSnapshot();
	}

	// Handle rewind playback
	if(m_Rewinding && !m_vHistory.empty())
	{
		int64_t Now = time_get();
		float dt = (float)(Now - m_LastUpdateTime) / (float)time_freq();
		m_LastUpdateTime = Now;

		float RewindMultiplier = (float)m_RewindSpeedPercent / 100.0f;
		m_RewindAccum += dt * RewindMultiplier * (float)m_TicksPerSecond;
		while(m_RewindAccum >= 1.0f && m_RewindPos > 0)
		{
			m_RewindPos--;
			m_RewindAccum -= 1.0f;
		}

		if(m_RewindPos <= 0)
		{
			m_RewindPos = 0;
		}
	}
	else
	{
		m_LastUpdateTime = time_get();
	}
}

void CTasTools::RecordSnapshot()
{
	if(Client()->State() != IClient::STATE_ONLINE)
		return;

	CStateSnapshot Snap;
	Snap.m_Tick = Client()->GameTick(g_Config.m_ClDummy);
	Snap.m_IntraTick = Client()->IntraGameTick(g_Config.m_ClDummy);

	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		Snap.m_aCharacters[i].m_Active = GameClient()->m_Snap.m_aCharacters[i].m_Active;
		if(Snap.m_aCharacters[i].m_Active)
		{
			Snap.m_aCharacters[i].m_Cur = GameClient()->m_Snap.m_aCharacters[i].m_Cur;
			Snap.m_aCharacters[i].m_Prev = GameClient()->m_Snap.m_aCharacters[i].m_Prev;
			if(GameClient()->m_aClients[i].m_Active)
			{
				Snap.m_aCharacters[i].m_RenderPos = GameClient()->m_aClients[i].m_RenderPos;
			}
			else
			{
				Snap.m_aCharacters[i].m_RenderPos = vec2(0.0f, 0.0f);
			}
		}
		else
		{
			Snap.m_aCharacters[i].m_Cur = {};
			Snap.m_aCharacters[i].m_Prev = {};
			Snap.m_aCharacters[i].m_RenderPos = vec2(0.0f, 0.0f);
		}
	}

	m_vHistory.push_back(Snap);
	m_RewindPos = (int)m_vHistory.size() - 1;

	// Trim old history if limit exceeded
	while((int)m_vHistory.size() > MAX_HISTORY)
	{
		m_vHistory.pop_front();
		if(m_RewindPos > 0)
			m_RewindPos--;
	}
}

void CTasTools::TogglePause()
{
	SetPaused(!m_Paused);
}

void CTasTools::SetPaused(bool Paused)
{
	if(m_Paused == Paused)
		return;

	m_Paused = Paused;
	if(m_Paused)
	{
		m_PauseTick = Client()->GameTick(g_Config.m_ClDummy);
		m_PauseIntraTick = Client()->IntraGameTick(g_Config.m_ClDummy);
	}
}

void CTasTools::SetTicksPerSecond(int Tps)
{
	m_TicksPerSecond = std::clamp(Tps, 1, 500);
	m_SpeedFactor = (float)m_TicksPerSecond / 50.0f;
	m_SpeedPercent = (int)(m_SpeedFactor * 100.0f);
}

void CTasTools::SetSpeedPercent(int Percent)
{
	m_SpeedPercent = std::clamp(Percent, 2, 1000);
	m_SpeedFactor = (float)m_SpeedPercent / 100.0f;
	m_TicksPerSecond = std::clamp((int)(50.0f * m_SpeedFactor), 1, 500);
}

void CTasTools::SetRewindSpeedPercent(int Percent)
{
	m_RewindSpeedPercent = std::clamp(Percent, 25, 500);
}

void CTasTools::StartRewind()
{
	if(m_vHistory.empty())
		return;

	m_Rewinding = true;
	m_RewindPos = (int)m_vHistory.size() - 1;
	m_RewindAccum = 0.0f;
	m_LastUpdateTime = time_get();
	m_Paused = false;
}

void CTasTools::StopRewind()
{
	m_Rewinding = false;
	m_RewindAccum = 0.0f;
}

void CTasTools::ToggleRewind()
{
	if(m_Rewinding)
		StopRewind();
	else
		StartRewind();
}

void CTasTools::StepForward()
{
	if(m_Rewinding && m_RewindPos < (int)m_vHistory.size() - 1)
	{
		m_RewindPos++;
	}
}

void CTasTools::StepBackward()
{
	if(!m_vHistory.empty())
	{
		if(!m_Rewinding)
		{
			m_Rewinding = true;
			m_RewindPos = (int)m_vHistory.size() - 1;
		}

		if(m_RewindPos > 0)
		{
			m_RewindPos--;
		}
	}
}

const CTasTools::CStateSnapshot *CTasTools::GetRewindSnapshot() const
{
	if(!m_Rewinding || m_vHistory.empty())
		return nullptr;

	int Pos = std::clamp(m_RewindPos, 0, (int)m_vHistory.size() - 1);
	return &m_vHistory[Pos];
}
