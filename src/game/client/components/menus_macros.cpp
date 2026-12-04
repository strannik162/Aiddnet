/* Вкладка Macros — запись и воспроизведение макросов. */
#include "menus.h"

#include <base/color.h>
#include <base/math.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/graphics.h>
#include <engine/keys.h>
#include <engine/shared/config.h>
#include <engine/textrender.h>

#include <game/client/components/macros.h>
#include <game/client/gameclient.h>
#include <game/client/ui.h>
#include <game/collision.h>
#include <game/mapitems.h>

#include <algorithm>
#include <string>
#include <vector>

static void MacroFormatTicks(char *pBuf, int BufSize, int Ticks)
{
	str_format(pBuf, BufSize, "%d тиков (%.1f с)", Ticks, Ticks / (float)CMacros::TICK_SPEED);
}

void CMenus::RenderMacros(CUIRect MainView)
{
	CMacros *pMacros = &GameClient()->m_Macros;

	static bool s_FarmEditorOpen = false;

	// ── Редактор фарм-зон (карта + выделение рамками мышью) ──────────────────
	if(s_FarmEditorOpen)
	{
		static std::vector<IGraphics::CQuadItem> s_vSolid, s_vFreeze, s_vDeath;
		static float s_CacheScale = -1.0f, s_CacheOffX = 0.0f, s_CacheOffY = 0.0f;
		static int s_CacheW = -1, s_CacheH = -1;
		static bool s_Dragging = false;
		static vec2 s_DragA = vec2(0.0f, 0.0f);
		static vec2 s_DragB = vec2(0.0f, 0.0f);
		static float s_Zoom = 1.0f;
		static vec2 s_ViewCenter = vec2(-1.0f, -1.0f);
		static vec2 s_LastMouse = vec2(0.0f, 0.0f);

		MainView.Draw(ColorRGBA(0.03f, 0.05f, 0.08f, 1.0f), IGraphics::CORNER_B, 10.0f);
		MainView.Margin(10.0f, &MainView);

		CUIRect Row, MapArea, Buttons;
		MainView.HSplitTop(20.0f, &Row, &MainView);
		Ui()->DoLabel(&Row, "ЛКМ — рамка фарма, ПКМ — удалить зону, колесо — зум, СКМ — двигать карту.", 12.0f, TEXTALIGN_ML);

		MainView.HSplitTop(6.0f, nullptr, &MainView);
		MainView.HSplitBottom(30.0f, &MapArea, &Buttons);
		MainView.HSplitTop(6.0f, nullptr, &MainView);

		CCollision *pCol = GameClient()->Collision();
		const int W = pCol != nullptr ? pCol->GetWidth() : 0;
		const int H = pCol != nullptr ? pCol->GetHeight() : 0;
		const float WorldW = W * 32.0f;
		const float WorldH = H * 32.0f;

		if(W != s_CacheW || H != s_CacheH)
		{
			s_Zoom = 1.0f;
			s_ViewCenter = vec2(WorldW * 0.5f, WorldH * 0.5f);
		}

		const float FitScale = (W > 0 && H > 0) ? std::min(MapArea.w / WorldW, MapArea.h / WorldH) : 1.0f;
		const float Scale = FitScale * s_Zoom;

		if(s_ViewCenter.x < 0.0f || W == 0)
			s_ViewCenter = vec2(WorldW * 0.5f, WorldH * 0.5f);

		const vec2 Mouse = Ui()->MousePos();

		// зум колесом — точка под курсором остаётся на месте
		if(MapArea.Inside(Mouse) && Input()->KeyPress(KEY_MOUSE_WHEEL_UP))
			s_Zoom = std::min(s_Zoom * 1.25f, 24.0f);
		if(MapArea.Inside(Mouse) && Input()->KeyPress(KEY_MOUSE_WHEEL_DOWN))
			s_Zoom = std::max(s_Zoom / 1.25f, 1.0f);

		const float ZoomedScale = FitScale * s_Zoom;
		{
			// сохраняем точку под курсором при смене масштаба
			const CUIRect PrevMapRect = {MapArea.x + MapArea.w * 0.5f - s_ViewCenter.x * Scale, MapArea.y + MapArea.h * 0.5f - s_ViewCenter.y * Scale, WorldW * Scale, WorldH * Scale};
			const vec2 WorldBefore = vec2((Mouse.x - PrevMapRect.x) / Scale, (Mouse.y - PrevMapRect.y) / Scale);
			s_ViewCenter.x = WorldBefore.x - (Mouse.x - (MapArea.x + MapArea.w * 0.5f)) / ZoomedScale;
			s_ViewCenter.y = WorldBefore.y - (Mouse.y - (MapArea.y + MapArea.h * 0.5f)) / ZoomedScale;
		}

		// перемещение карты средней кнопкой
		if(MapArea.Inside(Mouse) && Ui()->MouseButton(2))
		{
			if(Ui()->MouseButton(2))
				s_ViewCenter += (s_LastMouse - Mouse) / ZoomedScale;
		}
		s_LastMouse = Mouse;

		s_ViewCenter.x = std::clamp(s_ViewCenter.x, 0.0f, WorldW);
		s_ViewCenter.y = std::clamp(s_ViewCenter.y, 0.0f, WorldH);

		const CUIRect MapRect = {MapArea.x + MapArea.w * 0.5f - s_ViewCenter.x * ZoomedScale, MapArea.y + MapArea.h * 0.5f - s_ViewCenter.y * ZoomedScale, WorldW * ZoomedScale, WorldH * ZoomedScale};

		// кэш тайлов карты: только видимые тайлы, перестраивается при зуме/сдвиге
		if(pCol != nullptr && (s_CacheScale != ZoomedScale || s_CacheOffX != MapRect.x || s_CacheOffY != MapRect.y || s_CacheW != W || s_CacheH != H))
		{
			s_vSolid.clear();
			s_vFreeze.clear();
			s_vDeath.clear();
			const float Cell = ZoomedScale * 32.0f;
			const int Tx0 = std::clamp((int)floorf((MapArea.x - MapRect.x) / Cell), 0, W);
			const int Tx1 = std::clamp((int)ceilf((MapArea.x + MapArea.w - MapRect.x) / Cell), 0, W);
			const int Ty0 = std::clamp((int)floorf((MapArea.y - MapRect.y) / Cell), 0, H);
			const int Ty1 = std::clamp((int)ceilf((MapArea.y + MapArea.h - MapRect.y) / Cell), 0, H);
			for(int Ty = Ty0; Ty < Ty1; Ty++)
			{
				for(int Tx = Tx0; Tx < Tx1; Tx++)
				{
					const int Tile = pCol->GetCollisionAt(Tx * 32.0f + 16.0f, Ty * 32.0f + 16.0f);
					if(Tile != TILE_SOLID && Tile != TILE_NOHOOK && Tile != TILE_FREEZE && Tile != TILE_DEATH)
						continue;
					const IGraphics::CQuadItem Quad(MapRect.x + Tx * Cell, MapRect.y + Ty * Cell, Cell + 0.6f, Cell + 0.6f);
					if(Tile == TILE_FREEZE)
						s_vFreeze.push_back(Quad);
					else if(Tile == TILE_DEATH)
						s_vDeath.push_back(Quad);
					else
						s_vSolid.push_back(Quad);
				}
			}
			s_CacheScale = ZoomedScale;
			s_CacheOffX = MapRect.x;
			s_CacheOffY = MapRect.y;
			s_CacheW = W;
			s_CacheH = H;
		}

		// фон карты
		MapRect.Draw(ColorRGBA(0.08f, 0.1f, 0.14f, 1.0f), IGraphics::CORNER_NONE, 0.0f);

		Graphics()->TextureClear();
		Graphics()->QuadsBegin();
		auto DrawQuads = [this](const std::vector<IGraphics::CQuadItem> &vQuads) {
			const size_t Chunk = 4000;
			for(size_t i = 0; i < vQuads.size(); i += Chunk)
				Graphics()->QuadsDrawTL(&vQuads[i], (int)std::min(Chunk, vQuads.size() - i));
		};
		Graphics()->SetColor(0.38f, 0.42f, 0.48f, 1.0f);
		DrawQuads(s_vSolid);
		Graphics()->SetColor(0.3f, 0.5f, 0.85f, 1.0f);
		DrawQuads(s_vFreeze);
		Graphics()->SetColor(0.8f, 0.25f, 0.25f, 1.0f);
		DrawQuads(s_vDeath);
		Graphics()->QuadsEnd();

		// существующие зоны
		for(int i = 0; i < pMacros->FarmZoneCount(); i++)
		{
			const CMacros::SFarmZone *pZone = pMacros->FarmZone(i);
			if(pZone == nullptr)
				continue;
			CUIRect ZoneRect;
			ZoneRect.x = MapRect.x + pZone->m_Min.x * ZoomedScale;
			ZoneRect.y = MapRect.y + pZone->m_Min.y * ZoomedScale;
			ZoneRect.w = (pZone->m_Max.x - pZone->m_Min.x) * ZoomedScale;
			ZoneRect.h = (pZone->m_Max.y - pZone->m_Min.y) * ZoomedScale;
			const bool Occupied = pMacros->FarmZoneOccupied(i);
			ZoneRect.Draw(Occupied ? ColorRGBA(0.95f, 0.25f, 0.25f, 0.35f) : ColorRGBA(0.25f, 0.9f, 0.35f, 0.35f), IGraphics::CORNER_ALL, 2.0f);
			ZoneRect.DrawOutline(ColorRGBA(1.0f, 1.0f, 1.0f, 0.8f));
			char aLabel[16];
			str_format(aLabel, sizeof(aLabel), "%d", i + 1);
			Ui()->DoLabel(&ZoneRect, aLabel, 11.0f, TEXTALIGN_ML);
		}

		// взаимодействие
		const bool InMap = MapRect.Inside(Mouse);
		const vec2 World = vec2((Mouse.x - MapRect.x) / ZoomedScale, (Mouse.y - MapRect.y) / ZoomedScale);

		if(InMap && Ui()->MouseButton(0))
		{
			if(!s_Dragging)
			{
				s_Dragging = true;
				s_DragA = World;
			}
			s_DragB = World;
		}
		else if(s_Dragging)
		{
			s_Dragging = false;
			pMacros->FarmZonesAdd(s_DragA, s_DragB);
		}

		if(InMap && Ui()->MouseButtonClicked(1))
		{
			const int Index = pMacros->FarmZoneAt(World);
			if(Index >= 0)
				pMacros->FarmZonesRemoveAt(Index);
		}

		// предпросмотр выделения
		if(s_Dragging)
		{
			CUIRect DragRect;
			DragRect.x = MapRect.x + std::min(s_DragA.x, s_DragB.x) * ZoomedScale;
			DragRect.y = MapRect.y + std::min(s_DragA.y, s_DragB.y) * ZoomedScale;
			DragRect.w = absolute(s_DragB.x - s_DragA.x) * ZoomedScale;
			DragRect.h = absolute(s_DragB.y - s_DragA.y) * ZoomedScale;
			DragRect.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.15f), IGraphics::CORNER_ALL, 2.0f);
			DragRect.DrawOutline(ColorRGBA(1.0f, 1.0f, 1.0f, 0.9f));
		}

		// кнопки
		Buttons.HSplitTop(4.0f, nullptr, &Buttons);
		CUIRect CloseRect, ClearRect, ZoomOutRect, ZoomInRect, ResetRect, InfoRect;
		Buttons.VSplitLeft(140.0f, &CloseRect, &Buttons);
		Buttons.VSplitLeft(150.0f, &ClearRect, &Buttons);
		Buttons.VSplitLeft(36.0f, &ZoomOutRect, &Buttons);
		Buttons.VSplitLeft(36.0f, &ZoomInRect, &Buttons);
		Buttons.VSplitLeft(90.0f, &ResetRect, &Buttons);
		InfoRect = Buttons;
		CloseRect.VMargin(3.0f, &CloseRect);
		ClearRect.VMargin(3.0f, &ClearRect);
		ZoomOutRect.VMargin(3.0f, &ZoomOutRect);
		ZoomInRect.VMargin(3.0f, &ZoomInRect);
		ResetRect.VMargin(3.0f, &ResetRect);

		static CButtonContainer s_CloseButton;
		if(DoButton_Menu(&s_CloseButton, "Закрыть", 0, &CloseRect, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, ColorRGBA(0.25f, 0.5f, 0.75f, 0.7f)))
			s_FarmEditorOpen = false;

		static CButtonContainer s_ClearButton;
		if(DoButton_Menu(&s_ClearButton, "Очистить всё", 0, &ClearRect, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, ColorRGBA(0.7f, 0.25f, 0.2f, 0.6f)))
			pMacros->FarmZonesClear();

		static CButtonContainer s_ZoomOutButton;
		if(DoButton_Menu(&s_ZoomOutButton, "-", 0, &ZoomOutRect, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, ColorRGBA(0.4f, 0.4f, 0.4f, 0.6f)))
			s_Zoom = std::max(s_Zoom / 1.25f, 1.0f);

		static CButtonContainer s_ZoomInButton;
		if(DoButton_Menu(&s_ZoomInButton, "+", 0, &ZoomInRect, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, ColorRGBA(0.4f, 0.4f, 0.4f, 0.6f)))
			s_Zoom = std::min(s_Zoom * 1.25f, 24.0f);

		static CButtonContainer s_ResetButton;
		if(DoButton_Menu(&s_ResetButton, "Сброс", 0, &ResetRect, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, ColorRGBA(0.35f, 0.35f, 0.35f, 0.6f)))
		{
			s_Zoom = 1.0f;
			s_ViewCenter = vec2(WorldW * 0.5f, WorldH * 0.5f);
		}

		char aInfo[160];
		str_format(aInfo, sizeof(aInfo), "Зон: %d  |  зум: %.2fx  (зелёная — свободна, красная — занята)", pMacros->FarmZoneCount(), s_Zoom);
		Ui()->DoLabel(&InfoRect, aInfo, 11.0f, TEXTALIGN_MR);
		return;
	}

	CUIRect Header, Row, Section;

	MainView.Draw(ms_ColorTabbarActive, IGraphics::CORNER_B, 10.0f);
	MainView.Margin(12.0f, &MainView);

	// ── Заголовок и состояние ────────────────────────────────────────────────
	MainView.HSplitTop(28.0f, &Header, &MainView);
	{
		CUIRect TitleRect, StateRect;
		Header.VSplitLeft(220.0f, &TitleRect, &StateRect);
		Ui()->DoLabel(&TitleRect, "Макросы", 20.0f, TEXTALIGN_ML);

		const char *pState = "ОЖИДАНИЕ";
		ColorRGBA StateColor(0.4f, 0.4f, 0.4f, 0.7f);
		if(pMacros->IsRecording())
		{
			pState = "ЗАПИСЬ";
			StateColor = ColorRGBA(0.8f, 0.2f, 0.2f, 0.85f);
		}
		else if(pMacros->IsPlaying())
		{
			pState = "ВОСПРОИЗВЕДЕНИЕ";
			StateColor = ColorRGBA(0.2f, 0.7f, 0.3f, 0.85f);
		}

		StateRect.Draw(StateColor, IGraphics::CORNER_ALL, 6.0f);
		Ui()->DoLabel(&StateRect, pState, 13.0f, TEXTALIGN_MC);
	}
	MainView.HSplitTop(10.0f, nullptr, &MainView);

	// ── Кнопки управления ────────────────────────────────────────────────────
	MainView.HSplitTop(34.0f, &Row, &MainView);
	{
		CUIRect BtnRecord, BtnStop, BtnPlay, BtnSync, BtnLoop;
		const float BtnWidth = Row.w / 5.0f;
		Row.VSplitLeft(BtnWidth, &BtnRecord, &Row);
		Row.VSplitLeft(BtnWidth, &BtnStop, &Row);
		Row.VSplitLeft(BtnWidth, &BtnPlay, &Row);
		Row.VSplitLeft(BtnWidth, &BtnSync, &BtnLoop);

		BtnRecord.VMargin(3.0f, &BtnRecord);
		BtnStop.VMargin(3.0f, &BtnStop);
		BtnPlay.VMargin(3.0f, &BtnPlay);
		BtnSync.VMargin(3.0f, &BtnSync);
		BtnLoop.VMargin(3.0f, &BtnLoop);

		static CButtonContainer s_RecordButton;
		if(DoButton_Menu(&s_RecordButton, "Запись", pMacros->IsRecording() ? 1 : 0, &BtnRecord, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, ColorRGBA(0.75f, 0.25f, 0.2f, 0.7f)))
		{
			pMacros->StartRecording();
		}

		static CButtonContainer s_StopButton;
		if(DoButton_Menu(&s_StopButton, "Стоп", 0, &BtnStop, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, ColorRGBA(0.45f, 0.45f, 0.45f, 0.6f)))
		{
			pMacros->Stop();
		}

		static CButtonContainer s_PlayButton;
		if(DoButton_Menu(&s_PlayButton, "Играть", pMacros->IsPlaying() ? 1 : 0, &BtnPlay, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, ColorRGBA(0.25f, 0.6f, 0.3f, 0.7f)))
		{
			pMacros->Play();
		}

		static CButtonContainer s_SyncButton;
		if(DoButton_Menu(&s_SyncButton, "Синк", 0, &BtnSync, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, ColorRGBA(0.3f, 0.45f, 0.75f, 0.6f)))
		{
			pMacros->SyncToNearest();
		}

		static CButtonContainer s_LoopButton;
		char aLoopLabel[32];
		str_format(aLoopLabel, sizeof(aLoopLabel), "Луп: %s", pMacros->Loop() ? "вкл" : "выкл");
		if(DoButton_Menu(&s_LoopButton, aLoopLabel, pMacros->Loop() ? 1 : 0, &BtnLoop, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, pMacros->Loop() ? ColorRGBA(0.2f, 0.65f, 0.35f, 0.7f) : ColorRGBA(0.4f, 0.4f, 0.4f, 0.5f)))
		{
			pMacros->SetLoop(!pMacros->Loop());
		}
	}
	MainView.HSplitTop(8.0f, nullptr, &MainView);

	// ── Информация о буфере ──────────────────────────────────────────────────
	MainView.HSplitTop(18.0f, &Row, &MainView);
	{
		char aBuf[256];
		const char *pName = pMacros->LoadedDisplay()[0] != '\0' ? pMacros->LoadedDisplay() : (pMacros->LoadedName()[0] != '\0' ? pMacros->LoadedName() : "(без имени)");
		const int Frames = pMacros->FrameCount();
		if(Frames > 0)
		{
			char aTicks[96];
			MacroFormatTicks(aTicks, sizeof(aTicks), Frames);
			if(pMacros->IsPlaying())
				str_format(aBuf, sizeof(aBuf), "Макрос: %s — %s, кадр %d", pName, aTicks, pMacros->PlayPos());
			else
				str_format(aBuf, sizeof(aBuf), "Макрос: %s — %s", pName, aTicks);
		}
		else
		{
			str_copy(aBuf, "Буфер пуст — нажми «Запись» и проиграй маршрут", sizeof(aBuf));
		}
		Ui()->DoLabel(&Row, aBuf, 12.0f, TEXTALIGN_ML);
	}

	MainView.HSplitTop(4.0f, nullptr, &MainView);

	MainView.HSplitTop(18.0f, &Row, &MainView);
	{
		char aBuf[256];
		str_format(aBuf, sizeof(aBuf), "Порог рассинхрона: %d юнитов | автосинк: %s | %s",
			pMacros->Tolerance(), pMacros->AutoSync() ? "вкл" : "выкл",
			pMacros->Status()[0] != '\0' ? pMacros->Status() : "");
		Ui()->DoLabel(&Row, aBuf, 11.0f, TEXTALIGN_ML);
	}
	MainView.HSplitTop(10.0f, nullptr, &MainView);

	// ── Сохранение ───────────────────────────────────────────────────────────
	MainView.HSplitTop(26.0f, &Row, &MainView);
	{
		CUIRect EditRect, SaveRect, FarmRect;
		Row.VSplitLeft(Row.w - 120.0f - 150.0f, &EditRect, &Row);
		Row.VSplitLeft(120.0f, &SaveRect, &FarmRect);
		EditRect.VMargin(3.0f, &EditRect);
		SaveRect.VMargin(3.0f, &SaveRect);
		FarmRect.VMargin(3.0f, &FarmRect);

		m_MacroNameInput.SetEmptyText("имя макроса (необязательно)");
		Ui()->DoEditBox(&m_MacroNameInput, &EditRect, 13.0f);

		static CButtonContainer s_SaveButton;
		if(DoButton_Menu(&s_SaveButton, "Сохранить", 0, &SaveRect, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, ColorRGBA(0.25f, 0.5f, 0.75f, 0.65f)))
		{
			pMacros->Save(m_MacroNameInput.GetString());
			m_MacroNameInput.Clear();
		}

		static CButtonContainer s_FarmMapButton;
		char aFarmLabel[64];
		str_format(aFarmLabel, sizeof(aFarmLabel), "Карта/фармы (%d)", pMacros->FarmZoneCount());
		if(DoButton_Menu(&s_FarmMapButton, aFarmLabel, 0, &FarmRect, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, ColorRGBA(0.3f, 0.55f, 0.3f, 0.65f)))
		{
			pMacros->FarmZonesLoad();
			s_FarmEditorOpen = true;
		}
	}
	MainView.HSplitTop(10.0f, nullptr, &MainView);

	// ── Бот маршрутов ────────────────────────────────────────────────────────
	MainView.HSplitTop(34.0f, &Row, &MainView);
	{
		CUIRect BtnBot, BtnRadius, BtnLoop, BtnReset;
		const float BtnWidth = Row.w / 4.0f;
		Row.VSplitLeft(BtnWidth, &BtnBot, &Row);
		Row.VSplitLeft(BtnWidth, &BtnRadius, &Row);
		Row.VSplitLeft(BtnWidth, &BtnLoop, &BtnReset);

		BtnBot.VMargin(3.0f, &BtnBot);
		BtnRadius.VMargin(3.0f, &BtnRadius);
		BtnLoop.VMargin(3.0f, &BtnLoop);
		BtnReset.VMargin(3.0f, &BtnReset);

		static CButtonContainer s_BotButton;
		char aBotLabel[32];
		str_format(aBotLabel, sizeof(aBotLabel), "БОТ: %s", pMacros->BotEnabled() ? "вкл" : "выкл");
		if(DoButton_Menu(&s_BotButton, aBotLabel, pMacros->BotEnabled() ? 1 : 0, &BtnBot, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, pMacros->BotEnabled() ? ColorRGBA(0.8f, 0.42f, 0.15f, 0.85f) : ColorRGBA(0.4f, 0.4f, 0.4f, 0.5f)))
		{
			pMacros->BotToggle();
		}

		static CButtonContainer s_BotRadiusButton;
		char aRadiusLabel[32];
		str_format(aRadiusLabel, sizeof(aRadiusLabel), "Радиус: %d", pMacros->BotArriveRadius());
		if(DoButton_Menu(&s_BotRadiusButton, aRadiusLabel, 0, &BtnRadius, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, ColorRGBA(0.4f, 0.4f, 0.4f, 0.5f)))
		{
			pMacros->BotSetArriveRadius(pMacros->BotArriveRadius() >= 192 ? 32 : pMacros->BotArriveRadius() * 2);
		}

		static CButtonContainer s_BotLoopButton;
		char aBotLoopLabel[32];
		str_format(aBotLoopLabel, sizeof(aBotLoopLabel), "Круг: %s", pMacros->BotLoop() ? "вкл" : "выкл");
		if(DoButton_Menu(&s_BotLoopButton, aBotLoopLabel, pMacros->BotLoop() ? 1 : 0, &BtnLoop, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, pMacros->BotLoop() ? ColorRGBA(0.2f, 0.65f, 0.35f, 0.7f) : ColorRGBA(0.4f, 0.4f, 0.4f, 0.5f)))
		{
			pMacros->BotSetLoop(!pMacros->BotLoop());
		}

		static CButtonContainer s_BotResetButton;
		char aBotResetLabel[32];
		str_format(aBotResetLabel, sizeof(aBotResetLabel), "Ресет: %s", pMacros->BotAutoReset() ? "вкл" : "выкл");
		if(DoButton_Menu(&s_BotResetButton, aBotResetLabel, pMacros->BotAutoReset() ? 1 : 0, &BtnReset, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, pMacros->BotAutoReset() ? ColorRGBA(0.65f, 0.3f, 0.2f, 0.75f) : ColorRGBA(0.4f, 0.4f, 0.4f, 0.5f)))
		{
			pMacros->BotSetAutoReset(!pMacros->BotAutoReset());
		}
	}
	MainView.HSplitTop(4.0f, nullptr, &MainView);

	MainView.HSplitTop(18.0f, &Row, &MainView);
	{
		static const char *const s_apBotStates[] = {"выкл", "играю маршрут", "возврат на маршрут", "иду к точке (A*)", "дошёл", "жду респаун/маршруты", "расчищаю путь"};
		char aBuf[256];
		if(pMacros->BotEnabled() && pMacros->BotFarmsBusy())
		{
			Row.Draw(ColorRGBA(0.9f, 0.3f, 0.2f, 0.25f), IGraphics::CORNER_ALL, 4.0f);
			str_copy(aBuf, "Бот: ВСЕ ФАРМЫ С МАРШРУТАМИ ЗАНЯТЫ — стою на месте и жду", sizeof(aBuf));
			Ui()->DoLabel(&Row, aBuf, 11.0f, TEXTALIGN_ML);
		}
		else if(pMacros->BotEnabled())
		{
			const int StateIdx = std::clamp(pMacros->BotState(), 0, (int)(sizeof(s_apBotStates) / sizeof(s_apBotStates[0])) - 1);
			str_format(aBuf, sizeof(aBuf), "Бот: %s | маршрут: %s | точка: (%.0f, %.0f) | маршрутов: %d",
				s_apBotStates[StateIdx],
				pMacros->BotPathName()[0] != '\0' ? pMacros->BotPathName() : "—",
				pMacros->BotDest().x, pMacros->BotDest().y,
				pMacros->BotPathCount());
			Ui()->DoLabel(&Row, aBuf, 11.0f, TEXTALIGN_ML);
		}
		else
		{
			str_copy(aBuf, "Бот выключен — «БОТ» (точка = конец макроса) или macro_bot <x> <y>", sizeof(aBuf));
			Ui()->DoLabel(&Row, aBuf, 11.0f, TEXTALIGN_ML);
		}
	}
	MainView.HSplitTop(10.0f, nullptr, &MainView);

	// ── Выбор макроса (выпадающий список из всех сохранённых) ────────────────
	static std::vector<CMacros::SMacroEntry> s_vEntries;
	static int64_t s_LastRefresh = 0;
	static bool s_SelectOpen = false;
	static int s_SelectScroll = 0;
	static CUIRect s_SelectAnchor = {0.0f, 0.0f, 0.0f, 0.0f};
	static CButtonContainer s_aEntryButtons[10];
	static CButtonContainer s_ScrollUpButton;
	static CButtonContainer s_ScrollDownButton;

	// ВАЖНО: time_get() — наносекунды (как time_freq()), а не time() в секундах,
	// иначе условие «прошло 2 с» никогда не выполнялось и список не загружался.
	const int64_t Now = time_get();
	if(Now - s_LastRefresh > time_freq() * 2 || s_LastRefresh == 0)
	{
		s_vEntries = pMacros->ListMacroEntries();
		s_LastRefresh = Now;
	}

	MainView.HSplitTop(26.0f, &Row, &MainView);
	{
		CUIRect SelRect, PlayRect, DeleteRect, DestRect;
		Row.VSplitLeft(Row.w - 320.0f, &SelRect, &Row);
		Row.VSplitLeft(100.0f, &PlayRect, &Row);
		Row.VSplitLeft(100.0f, &DeleteRect, &DestRect);
		SelRect.VMargin(3.0f, &SelRect);
		PlayRect.VMargin(3.0f, &PlayRect);
		DeleteRect.VMargin(3.0f, &DeleteRect);
		DestRect.VMargin(3.0f, &DestRect);
		s_SelectAnchor = SelRect;

		const char *pSelDisplay = "выбери макрос из списка";
		for(const CMacros::SMacroEntry &Entry : s_vEntries)
		{
			if(str_comp(pMacros->Selected(), Entry.m_File.c_str()) == 0)
			{
				pSelDisplay = Entry.m_Display.c_str();
				break;
			}
		}

		static CButtonContainer s_SelectButton;
		char aSelLabel[128];
		str_format(aSelLabel, sizeof(aSelLabel), "%.60s %s", pSelDisplay, s_SelectOpen ? "▲" : "▼");
		if(DoButton_Menu(&s_SelectButton, aSelLabel, s_SelectOpen ? 1 : 0, &SelRect, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, ColorRGBA(0.3f, 0.42f, 0.7f, 0.75f)))
		{
			s_SelectOpen = !s_SelectOpen;
			s_SelectScroll = 0;
			if(s_SelectOpen)
			{
				// при открытии списка обновляем его сразу (чтобы новые сохранения были видны)
				s_vEntries = pMacros->ListMacroEntries();
				s_LastRefresh = Now;
			}
		}

		static CButtonContainer s_PlaySelButton;
		if(DoButton_Menu(&s_PlaySelButton, "Играть", 0, &PlayRect, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, ColorRGBA(0.25f, 0.6f, 0.3f, 0.65f)))
		{
			if(pMacros->Selected()[0] != '\0' && pMacros->Load(pMacros->Selected()))
				pMacros->Play();
		}

		static CButtonContainer s_DeleteSelButton;
		if(DoButton_Menu(&s_DeleteSelButton, "Удалить", 0, &DeleteRect, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, ColorRGBA(0.7f, 0.25f, 0.2f, 0.55f)))
		{
			if(pMacros->Selected()[0] != '\0')
			{
				pMacros->Delete(pMacros->Selected());
				s_vEntries = pMacros->ListMacroEntries();
			}
		}

		static CButtonContainer s_DestButton;
		if(DoButton_Menu(&s_DestButton, "Точка=конец", 0, &DestRect, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, ColorRGBA(0.25f, 0.5f, 0.75f, 0.65f)))
		{
			// точка назначения = последний кадр выбранного макроса, и сразу старт бота
			if(pMacros->Selected()[0] != '\0' && pMacros->Load(pMacros->Selected()))
			{
				vec2 End;
				if(pMacros->GetLoadedEnd(End))
					pMacros->BotSetDest(End, true);
			}
		}
	}
	MainView.HSplitTop(6.0f, nullptr, &MainView);

	MainView.HSplitTop(18.0f, &Row, &MainView);
	{
		char aBuf[256];
		if(pMacros->LoadedName()[0] != '\0')
			str_format(aBuf, sizeof(aBuf), "Выбран: %s — %d тиков (%.1f с). «Играть» — воспроизвести, «БОТ» — идти к концу выбранного макроса.",
				pMacros->LoadedDisplay()[0] != '\0' ? pMacros->LoadedDisplay() : pMacros->LoadedName(),
				pMacros->FrameCount(), pMacros->FrameCount() / (float)CMacros::TICK_SPEED);
		else
			str_copy(aBuf, "Макрос не выбран — нажми на список и выбери из всех сохранённых", sizeof(aBuf));
		Ui()->DoLabel(&Row, aBuf, 10.0f, TEXTALIGN_ML);
	}

	MainView.HSplitTop(8.0f, nullptr, &MainView);
	if(MainView.h > 10.0f)
	{
		MainView.HSplitTop(18.0f, &Row, &MainView);
		Ui()->DoLabel(&Row, "Бот: macro_bot <x> <y> — идёт к точке по твоим макросам; сбит → возврат A*, путь закрыт → другой маршрут.", 10.0f, TEXTALIGN_ML);
	}

	// ── Выпадающий список (рисуется последним, чтобы быть поверх вкладки) ─────
	if(s_SelectOpen)
	{
		const int Total = (int)s_vEntries.size();
		const int MaxVisible = 10;
		const int Visible = std::min(Total, MaxVisible);
		const bool NeedScroll = Total > MaxVisible;

		CUIRect Full = s_SelectAnchor;
		Full.y += Full.h + 2.0f;
		Full.h = (Visible > 0 ? Visible * 22.0f : 22.0f) + (NeedScroll ? 44.0f : 8.0f);
		Full.Draw(ColorRGBA(0.04f, 0.07f, 0.11f, 0.98f), IGraphics::CORNER_ALL, 6.0f);

		CUIRect Drop = Full;
		Drop.Margin(4.0f, &Drop);

		s_SelectScroll = std::clamp(s_SelectScroll, 0, std::max(0, Total - MaxVisible));

		if(Total == 0)
		{
			Ui()->DoLabel(&Drop, "макросов нет — запиши и сохрани", 11.0f, TEXTALIGN_MC);
		}
		else
		{
			for(int i = 0; i < Visible; i++)
			{
				const int EntryIdx = s_SelectScroll + i;
				if(EntryIdx >= Total)
					break;

				CUIRect Item;
				Drop.HSplitTop(22.0f, &Item, &Drop);
				Item.VMargin(1.0f, &Item);

				const CMacros::SMacroEntry &Entry = s_vEntries[EntryIdx];
				const bool IsSel = str_comp(pMacros->Selected(), Entry.m_File.c_str()) == 0;
				char aLabel[128];
				if(Entry.m_Display.size() > 40)
					str_format(aLabel, sizeof(aLabel), "%.37s...", Entry.m_Display.c_str());
				else
					str_copy(aLabel, Entry.m_Display.c_str(), sizeof(aLabel));

				if(DoButton_Menu(&s_aEntryButtons[i], aLabel, IsSel ? 1 : 0, &Item, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 4.0f, 0.0f,
						IsSel ? ColorRGBA(0.25f, 0.6f, 0.3f, 0.85f) : ColorRGBA(1.0f, 1.0f, 1.0f, 0.22f)))
				{
					pMacros->Load(Entry.m_File.c_str());
					s_SelectOpen = false;
				}
			}

			if(NeedScroll)
			{
				CUIRect UpRect, DownRect;
				Drop.HSplitTop(20.0f, &UpRect, &Drop);
				Drop.HSplitTop(20.0f, &DownRect, &Drop);
				char aUp[48], aDown[48];
				str_format(aUp, sizeof(aUp), "▲ выше (%d)", s_SelectScroll);
				str_format(aDown, sizeof(aDown), "▼ ниже (%d)", Total - s_SelectScroll - Visible);
				if(DoButton_Menu(&s_ScrollUpButton, aUp, 0, &UpRect, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 4.0f, 0.0f, ColorRGBA(0.35f, 0.35f, 0.35f, 0.6f)))
					s_SelectScroll = std::max(0, s_SelectScroll - MaxVisible);
				if(DoButton_Menu(&s_ScrollDownButton, aDown, 0, &DownRect, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 4.0f, 0.0f, ColorRGBA(0.35f, 0.35f, 0.35f, 0.6f)))
					s_SelectScroll = std::min(std::max(0, Total - MaxVisible), s_SelectScroll + MaxVisible);
			}
		}

		// закрытие кликом мимо
		if(Ui()->MouseButtonClicked(0) && !Full.Inside(Ui()->MousePos()) && !s_SelectAnchor.Inside(Ui()->MousePos()))
			s_SelectOpen = false;
	}
}
