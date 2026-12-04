/* TAS Tools for DDNet - Tool-Assisted Speedrun utilities */
#ifndef GAME_CLIENT_COMPONENTS_TAS_H
#define GAME_CLIENT_COMPONENTS_TAS_H

#include <game/client/component.h>
#include <base/vmath.h>
#include <engine/shared/protocol.h>
#include <generated/protocol.h>

#include <deque>

class CTasTools : public CComponent
{
	friend class CMenus;
	friend class CGameClient;

public:
	CTasTools();

	int Sizeof() const override { return sizeof(*this); }
	void OnInit() override;
	void OnRender() override;
	void OnReset() override;

	// TAS State
	bool IsPaused() const { return m_Paused; }
	bool IsRewinding() const { return m_Rewinding; }
	float SpeedFactor() const { return m_SpeedFactor; }
	float RewindSpeed() const { return (float)m_RewindSpeedPercent / 100.0f; }
	int TicksPerSecond() const { return m_TicksPerSecond; }
	int SpeedPercent() const { return m_SpeedPercent; }
	int RewindSpeedPercent() const { return m_RewindSpeedPercent; }

	// Controls
	void TogglePause();
	void SetPaused(bool Paused);
	void SetTicksPerSecond(int Tps);
	void SetSpeedPercent(int Percent);
	void SetRewindSpeedPercent(int Percent);
	void StartRewind();
	void StopRewind();
	void ToggleRewind();
	void StepForward();
	void StepBackward();

	// Snapshot history size and position
	size_t HistorySize() const { return m_vHistory.size(); }
	int RewindPosition() const { return m_RewindPos; }

	// State snapshot for rewind
	struct CStateSnapshot
	{
		int m_Tick;
		float m_IntraTick;

		// Character state for all active clients
		struct CCharState
		{
			bool m_Active;
			CNetObj_Character m_Cur;
			CNetObj_Character m_Prev;
			vec2 m_RenderPos;
		};
		CCharState m_aCharacters[MAX_CLIENTS];
	};

	// Access to snapshots for rendering
	const CStateSnapshot *GetRewindSnapshot() const;

	// Speed presets
	static constexpr int SPEED_TPS_PRESETS[] = {5, 10, 25, 50, 75, 100, 150, 250};
	static constexpr int NUM_TPS_PRESETS = sizeof(SPEED_TPS_PRESETS) / sizeof(SPEED_TPS_PRESETS[0]);

	static constexpr int REWIND_SPEED_PRESETS[] = {50, 100, 150, 200, 300};
	static constexpr int NUM_REWIND_PRESETS = sizeof(REWIND_SPEED_PRESETS) / sizeof(REWIND_SPEED_PRESETS[0]);

private:
	// TAS state
	bool m_Paused;
	bool m_Rewinding;
	float m_SpeedFactor;         // Derived from m_TicksPerSecond / 50.0f
	int m_TicksPerSecond;        // 1 to 500 tps
	int m_SpeedPercent;          // 2% to 1000%
	int m_RewindSpeedPercent;    // 25% to 500%

	// Snapshot history for rewind (e.g. up to 15000 frames = 5 minutes at 50fps)
	static constexpr int MAX_HISTORY = 50 * 60 * 5;
	std::deque<CStateSnapshot> m_vHistory;
	int m_RewindPos;             // Current position in history during rewind
	float m_RewindAccum;         // Accumulator for fractional rewind steps

	// Timing
	int64_t m_LastUpdateTime;
	float m_PauseIntraTick;
	int m_PauseTick;

	// Record current state snapshot
	void RecordSnapshot();
};

#endif
