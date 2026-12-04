/* TAS Tools Menu Page for DDNet */
#include "menus.h"

#include <base/color.h>
#include <base/math.h>
#include <base/str.h>

#include <engine/graphics.h>
#include <engine/keys.h>
#include <engine/shared/config.h>
#include <engine/textrender.h>

#include <game/client/gameclient.h>
#include <game/client/ui.h>
#include <game/client/components/tas.h>
#include <game/localization.h>

#include <algorithm>

void CMenus::RenderTas(CUIRect MainView)
{
	CTasTools *pTas = &GameClient()->m_TasTools;

	CUIRect Header, Section, Row, Label;

	// Background container
	MainView.Draw(ms_ColorTabbarActive, IGraphics::CORNER_B, 10.0f);
	MainView.Margin(12.0f, &MainView);

	// ============================================================
	// Title & Status Bar
	// ============================================================
	MainView.HSplitTop(28.0f, &Header, &MainView);
	{
		CUIRect TitleRect, StateRect;
		Header.VSplitLeft(200.0f, &TitleRect, &StateRect);
		Ui()->DoLabel(&TitleRect, Localize("TAS Tools"), 20.0f, TEXTALIGN_ML);

		// Status pill
		const char *pStateText = Localize("PLAYING");
		ColorRGBA StateColor(0.2f, 0.7f, 0.3f, 0.7f);
		if(pTas->IsRewinding())
		{
			pStateText = Localize("REWINDING");
			StateColor = ColorRGBA(0.9f, 0.5f, 0.1f, 0.8f);
		}
		else if(pTas->IsPaused())
		{
			pStateText = Localize("PAUSED");
			StateColor = ColorRGBA(0.85f, 0.2f, 0.2f, 0.8f);
		}

		StateRect.Draw(StateColor, IGraphics::CORNER_ALL, 6.0f);
		Ui()->DoLabel(&StateRect, pStateText, 14.0f, TEXTALIGN_MC);
	}

	MainView.HSplitTop(10.0f, nullptr, &MainView);

	// ============================================================
	// Section 1: Playback Controls (Pause / Step / Rewind)
	// ============================================================
	MainView.HSplitTop(20.0f, &Header, &MainView);
	Header.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.3f), IGraphics::CORNER_T, 5.0f);
	Ui()->DoLabel(&Header, Localize("Playback & Rewind Controls"), 13.0f, TEXTALIGN_MC);

	MainView.HSplitTop(70.0f, &Section, &MainView);
	Section.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.15f), IGraphics::CORNER_B, 5.0f);
	Section.Margin(8.0f, &Section);

	// Row 1: Big action buttons
	Section.HSplitTop(30.0f, &Row, &Section);
	{
		CUIRect BtnPause, BtnRewind, BtnStepBack, BtnStepFwd;
		float BtnWidth = Row.w / 4.0f;

		Row.VSplitLeft(BtnWidth, &BtnPause, &Row);
		Row.VSplitLeft(BtnWidth, &BtnRewind, &Row);
		Row.VSplitLeft(BtnWidth, &BtnStepBack, &BtnStepFwd);

		BtnPause.VMargin(3.0f, &BtnPause);
		BtnRewind.VMargin(3.0f, &BtnRewind);
		BtnStepBack.VMargin(3.0f, &BtnStepBack);
		BtnStepFwd.VMargin(3.0f, &BtnStepFwd);

		// Pause / Resume button
		static CButtonContainer s_PauseButton;
		const char *pPauseLabel = pTas->IsPaused() ? Localize("Resume") : Localize("Pause");
		ColorRGBA PauseBtnColor = pTas->IsPaused() ?
			ColorRGBA(0.2f, 0.75f, 0.25f, 0.6f) :
			ColorRGBA(0.8f, 0.25f, 0.2f, 0.6f);

		if(DoButton_Menu(&s_PauseButton, pPauseLabel, 0, &BtnPause, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, PauseBtnColor))
		{
			pTas->TogglePause();
		}

		// Rewind toggle button
		static CButtonContainer s_RewindButton;
		const char *pRewindLabel = pTas->IsRewinding() ? Localize("Stop Rewind") : Localize("Rewind");
		ColorRGBA RewindBtnColor = pTas->IsRewinding() ?
			ColorRGBA(0.9f, 0.5f, 0.1f, 0.7f) :
			ColorRGBA(0.3f, 0.4f, 0.8f, 0.6f);

		if(DoButton_Menu(&s_RewindButton, pRewindLabel, 0, &BtnRewind, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, RewindBtnColor))
		{
			pTas->ToggleRewind();
		}

		// Step Backward
		static CButtonContainer s_StepBackButton;
		if(DoButton_Menu(&s_StepBackButton, Localize("< Step Tick"), 0, &BtnStepBack, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, ColorRGBA(0.4f, 0.45f, 0.6f, 0.5f)))
		{
			pTas->StepBackward();
		}

		// Step Forward
		static CButtonContainer s_StepFwdButton;
		if(DoButton_Menu(&s_StepFwdButton, Localize("Step Tick >"), 0, &BtnStepFwd, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, ColorRGBA(0.4f, 0.45f, 0.6f, 0.5f)))
		{
			pTas->StepForward();
		}
	}

	Section.HSplitTop(6.0f, nullptr, &Section);

	// Row 2: Timeline progress bar for rewind
	Section.HSplitTop(16.0f, &Row, &Section);
	{
		int HistCount = (int)pTas->HistorySize();
		int CurPos = pTas->RewindPosition();
		float Progress = (HistCount > 1) ? (float)CurPos / (float)(HistCount - 1) : 1.0f;

		// Draw background bar
		Row.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.35f), IGraphics::CORNER_ALL, 4.0f);

		// Draw fill
		CUIRect ProgressFill = Row;
		ProgressFill.w *= std::clamp(Progress, 0.0f, 1.0f);
		ProgressFill.Draw(ColorRGBA(0.2f, 0.6f, 0.95f, 0.7f), IGraphics::CORNER_ALL, 4.0f);

		// Text label inside progress bar
		char aBuf[64];
		str_format(aBuf, sizeof(aBuf), "%d / %d frames (%d%%)", CurPos + 1, HistCount, (int)(Progress * 100.0f));
		Ui()->DoLabel(&Row, aBuf, 10.0f, TEXTALIGN_MC);
	}

	MainView.HSplitTop(10.0f, nullptr, &MainView);

	// ============================================================
	// Section 2: Tick Speed & Game Speed
	// ============================================================
	MainView.HSplitTop(20.0f, &Header, &MainView);
	Header.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.3f), IGraphics::CORNER_T, 5.0f);
	Ui()->DoLabel(&Header, Localize("Tick Speed & Game Speed"), 13.0f, TEXTALIGN_MC);

	MainView.HSplitTop(95.0f, &Section, &MainView);
	Section.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.15f), IGraphics::CORNER_B, 5.0f);
	Section.Margin(8.0f, &Section);

	// Ticks Per Second Slider (1 - 250 tps)
	Section.HSplitTop(22.0f, &Row, &Section);
	{
		int OldTps = pTas->TicksPerSecond();
		int NewTps = OldTps;
		static int s_TpsScrollId = 0;
		if(Ui()->DoScrollbarOption(&s_TpsScrollId, &NewTps, &Row, Localize("Ticks per second"), 1, 250, &CUi::ms_LinearScrollbarScale, 0, " tps"))
		{
			pTas->SetTicksPerSecond(NewTps);
		}
	}

	Section.HSplitTop(6.0f, nullptr, &Section);

	// Speed percentage slider (10% - 500%)
	Section.HSplitTop(22.0f, &Row, &Section);
	{
		int OldPercent = pTas->SpeedPercent();
		int NewPercent = OldPercent;
		static int s_SpeedScrollId = 0;
		if(Ui()->DoScrollbarOption(&s_SpeedScrollId, &NewPercent, &Row, Localize("Game speed factor"), 10, 500, &CUi::ms_LinearScrollbarScale, 0, "%"))
		{
			pTas->SetSpeedPercent(NewPercent);
		}
	}

	Section.HSplitTop(6.0f, nullptr, &Section);

	// Quick TPS Presets
	Section.HSplitTop(22.0f, &Row, &Section);
	{
		Row.VSplitLeft(100.0f, &Label, &Row);
		Ui()->DoLabel(&Label, Localize("Quick TPS:"), 11.0f, TEXTALIGN_ML);

		static CButtonContainer s_aTpsButtons[CTasTools::NUM_TPS_PRESETS];
		float PresetWidth = Row.w / CTasTools::NUM_TPS_PRESETS;

		for(int i = 0; i < CTasTools::NUM_TPS_PRESETS; i++)
		{
			CUIRect PresetBtn;
			Row.VSplitLeft(PresetWidth, &PresetBtn, &Row);
			PresetBtn.VMargin(1.0f, &PresetBtn);

			int PresetTps = CTasTools::SPEED_TPS_PRESETS[i];
			char aBuf[16];
			str_format(aBuf, sizeof(aBuf), "%d", PresetTps);

			bool IsActive = (pTas->TicksPerSecond() == PresetTps);
			int Corners = IGraphics::CORNER_ALL;
			if(i == 0) Corners = IGraphics::CORNER_L;
			else if(i == CTasTools::NUM_TPS_PRESETS - 1) Corners = IGraphics::CORNER_R;
			else Corners = IGraphics::CORNER_NONE;

			ColorRGBA Color = IsActive ?
				ColorRGBA(0.2f, 0.7f, 0.3f, 0.7f) :
				ColorRGBA(0.4f, 0.4f, 0.4f, 0.4f);

			if(DoButton_Menu(&s_aTpsButtons[i], aBuf, IsActive ? 1 : 0, &PresetBtn, BUTTONFLAG_LEFT, nullptr, Corners, 3.0f, 0.0f, Color))
			{
				pTas->SetTicksPerSecond(PresetTps);
			}
		}
	}

	MainView.HSplitTop(10.0f, nullptr, &MainView);

	// ============================================================
	// Section 3: Rewind Speed Settings
	// ============================================================
	MainView.HSplitTop(20.0f, &Header, &MainView);
	Header.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.3f), IGraphics::CORNER_T, 5.0f);
	Ui()->DoLabel(&Header, Localize("Rewind Speed Settings"), 13.0f, TEXTALIGN_MC);

	MainView.HSplitTop(65.0f, &Section, &MainView);
	Section.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.15f), IGraphics::CORNER_B, 5.0f);
	Section.Margin(8.0f, &Section);

	// Rewind speed slider (25% - 500%)
	Section.HSplitTop(22.0f, &Row, &Section);
	{
		int OldRewind = pTas->RewindSpeedPercent();
		int NewRewind = OldRewind;
		static int s_RewindScrollId = 0;
		if(Ui()->DoScrollbarOption(&s_RewindScrollId, &NewRewind, &Row, Localize("Rewind playback speed"), 25, 500, &CUi::ms_LinearScrollbarScale, 0, "%"))
		{
			pTas->SetRewindSpeedPercent(NewRewind);
		}
	}

	Section.HSplitTop(6.0f, nullptr, &Section);

	// Quick Rewind Presets
	Section.HSplitTop(22.0f, &Row, &Section);
	{
		Row.VSplitLeft(100.0f, &Label, &Row);
		Ui()->DoLabel(&Label, Localize("Quick Speed:"), 11.0f, TEXTALIGN_ML);

		static CButtonContainer s_aRewindButtons[CTasTools::NUM_REWIND_PRESETS];
		float PresetWidth = Row.w / CTasTools::NUM_REWIND_PRESETS;

		for(int i = 0; i < CTasTools::NUM_REWIND_PRESETS; i++)
		{
			CUIRect PresetBtn;
			Row.VSplitLeft(PresetWidth, &PresetBtn, &Row);
			PresetBtn.VMargin(1.0f, &PresetBtn);

			int PresetSpeed = CTasTools::REWIND_SPEED_PRESETS[i];
			char aBuf[16];
			str_format(aBuf, sizeof(aBuf), "%.1fx", (float)PresetSpeed / 100.0f);

			bool IsActive = (pTas->RewindSpeedPercent() == PresetSpeed);
			int Corners = IGraphics::CORNER_ALL;
			if(i == 0) Corners = IGraphics::CORNER_L;
			else if(i == CTasTools::NUM_REWIND_PRESETS - 1) Corners = IGraphics::CORNER_R;
			else Corners = IGraphics::CORNER_NONE;

			ColorRGBA Color = IsActive ?
				ColorRGBA(0.9f, 0.5f, 0.1f, 0.7f) :
				ColorRGBA(0.4f, 0.4f, 0.4f, 0.4f);

			if(DoButton_Menu(&s_aRewindButtons[i], aBuf, IsActive ? 1 : 0, &PresetBtn, BUTTONFLAG_LEFT, nullptr, Corners, 3.0f, 0.0f, Color))
			{
				pTas->SetRewindSpeedPercent(PresetSpeed);
			}
		}
	}

	MainView.HSplitTop(10.0f, nullptr, &MainView);

	// ============================================================
	// Section 4: Diagnostics / Stats
	// ============================================================
	MainView.HSplitTop(20.0f, &Header, &MainView);
	Header.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.3f), IGraphics::CORNER_T, 5.0f);
	Ui()->DoLabel(&Header, Localize("Statistics & State"), 13.0f, TEXTALIGN_MC);

	MainView.HSplitTop(70.0f, &Section, &MainView);
	Section.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.15f), IGraphics::CORNER_B, 5.0f);
	Section.Margin(8.0f, &Section);

	CUIRect ColLeft, ColRight;
	Section.VSplitMid(&ColLeft, &ColRight, 10.0f);

	// Left column stats
	{
		CUIRect StatRow;
		ColLeft.HSplitTop(16.0f, &StatRow, &ColLeft);
		char aBuf[128];
		str_format(aBuf, sizeof(aBuf), "%s: %d", Localize("Game Tick"), Client()->GameTick(g_Config.m_ClDummy));
		Ui()->DoLabel(&StatRow, aBuf, 11.0f, TEXTALIGN_ML);

		ColLeft.HSplitTop(16.0f, &StatRow, &ColLeft);
		str_format(aBuf, sizeof(aBuf), "%s: %d", Localize("Prediction Tick"), Client()->PredGameTick(g_Config.m_ClDummy));
		Ui()->DoLabel(&StatRow, aBuf, 11.0f, TEXTALIGN_ML);
	}

	// Right column stats
	{
		CUIRect StatRow;
		ColRight.HSplitTop(16.0f, &StatRow, &ColRight);
		char aBuf[128];
		int TotalSec = (int)pTas->HistorySize() / 50;
		str_format(aBuf, sizeof(aBuf), "%s: %d:%02d (%d frames)", Localize("Buffer"), TotalSec / 60, TotalSec % 60, (int)pTas->HistorySize());
		Ui()->DoLabel(&StatRow, aBuf, 11.0f, TEXTALIGN_ML);

		ColRight.HSplitTop(16.0f, &StatRow, &ColRight);
		str_format(aBuf, sizeof(aBuf), "%s: %.2fx", Localize("Effective Speed"), pTas->SpeedFactor());
		Ui()->DoLabel(&StatRow, aBuf, 11.0f, TEXTALIGN_ML);
	}
}
