/* DDNet YOLO AI Overlay — реализация
 *
 * Интеллектуальный внутриигровой overlay:
 *   1. Проверка стен: сквозь стены цели подсвечиваются желтым, но прицел не наводится.
 *   2. Приоритет целей: незамороженные или находящиеся в сейф/анфриз зоне игроки
 *      всегда выбираются в первую очередь, даже если замороженный ближе.
 *   3. Мгновенный / быстрый снеп прямо на центр тишки.
 *   4. Компактные рамки под точный размер тишки.
 */

#include "yolo_overlay.h"

#include <base/color.h>
#include <base/dbg.h>
#include <base/math.h>
#include <base/vmath.h>

#include <engine/graphics.h>
#include <engine/shared/config.h>
#include <engine/textrender.h>

#include <generated/protocol.h>

#include <game/client/components/controls.h>
#include <game/client/components/macros.h>
#include <game/client/gameclient.h>
#include <game/collision.h>
#include <game/mapitems.h>

#include <algorithm>
#include <cmath>
#include <vector>

// ── CollectTees ───────────────────────────────────────────────────────────────

void CYoloOverlay::CollectTees(std::vector<SDetectedTee> &Out) const
{
	const int LocalId = GameClient()->m_Snap.m_LocalClientId;
	const vec2 LocalPos = (LocalId >= 0) ? GameClient()->m_aClients[LocalId].m_RenderPos : vec2(0, 0);

	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(!GameClient()->m_Snap.m_aCharacters[i].m_Active)
			continue;

		const vec2 WorldPos = GameClient()->m_aClients[i].m_RenderPos;
		const bool IsEnemy = (i != LocalId);

		// Проверка стен (Line of Sight)
		bool BlockedByWall = false;
		if(LocalId >= 0 && IsEnemy)
		{
			// Если трассировка луча встречает препятствие — игрок за стеной
			if(Collision()->IntersectLine(LocalPos, WorldPos, nullptr, nullptr) != 0)
			{
				BlockedByWall = true;
			}
		}

		// Проверка статуса заморозки
		bool IsFrozen = false;
		if(GameClient()->m_aClients[i].m_LiveFrozen ||
		   (GameClient()->m_aClients[i].m_FreezeEnd != 0) ||
		   (GameClient()->m_Snap.m_aCharacters[i].m_HasExtendedData &&
		    GameClient()->m_Snap.m_aCharacters[i].m_ExtendedData.m_FreezeEnd != 0))
		{
			IsFrozen = true;
		}

		// Проверка тайлов карты под ногами тишки
		const int Tile = Collision()->GetCollisionAt(WorldPos.x, WorldPos.y);
		const int FrontTile = Collision()->GetFrontCollisionAt(WorldPos.x, WorldPos.y);

		const bool InFreezeTile = (Tile == TILE_FREEZE || Tile == TILE_DFREEZE ||
		                          FrontTile == TILE_FREEZE || FrontTile == TILE_DFREEZE);

		const bool InSafeZone = (Tile == TILE_UNFREEZE || Tile == TILE_DUNFREEZE ||
		                         FrontTile == TILE_UNFREEZE || FrontTile == TILE_DUNFREEZE ||
		                         !InFreezeTile);

		// Игрок активен или может разморозиться
		const bool CanUnfreezeOrActive = (!IsFrozen) || InSafeZone;

		// Проверка наличия дополнительного прыжка (double jump)
		const auto &Char = GameClient()->m_Snap.m_aCharacters[i].m_Cur;
		bool HasAirJump = true;

		// Проверяем, находится ли персонаж в воздухе
		const bool InAir = !Collision()->CheckPoint(Char.m_X, Char.m_Y + 16);

		if(InAir)
		{
			// Если передаются расширенные данные DDNet
			if(GameClient()->m_Snap.m_aCharacters[i].m_HasExtendedDisplayInfo)
			{
				const auto &Ext = GameClient()->m_Snap.m_aCharacters[i].m_ExtendedData;
				if(Ext.m_Jumps > 0 && Ext.m_JumpedTotal >= 0)
				{
					if(Ext.m_JumpedTotal >= Ext.m_Jumps || (Ext.m_Jumps >= 2 && Ext.m_JumpedTotal >= 2))
					{
						HasAirJump = false;
					}
				}
				else if((Char.m_Jumped & 2) != 0)
				{
					HasAirJump = false;
				}
			}
			else
			{
				// Стандартный Teeworlds протокол: бит 2 означает использованный air jump
				if((Char.m_Jumped & 2) != 0)
				{
					HasAirJump = false;
				}
			}
		}
		else
		{
			// На земле дабл-джамп всегда доступен
			HasAirJump = true;
		}

		Out.push_back({i, WorldPos, IsEnemy, BlockedByWall, IsFrozen, CanUnfreezeOrActive, HasAirJump});
	}
}

// ── DrawBox ───────────────────────────────────────────────────────────────────

void CYoloOverlay::DrawBox(vec2 WorldPos, ColorRGBA Color, bool IsNearest, bool BlockedByWall) const
{
	const float S = m_BoxHalfSize;
	const float X1 = WorldPos.x - S;
	const float Y1 = WorldPos.y - S;
	const float W = S * 2.0f;
	const float H = S * 2.0f;
	const float T = IsNearest ? 2.5f : 1.5f;

	Graphics()->TextureClear();
	Graphics()->QuadsBegin();
	Graphics()->SetColor(Color);

	if(BlockedByWall)
	{
		// Для тех, кто за стеной: аккуратные уголки без сплошных сторон
		const float C = S * 0.45f;
		IGraphics::CQuadItem Corners[8] = {
			IGraphics::CQuadItem(X1, Y1, C, T),
			IGraphics::CQuadItem(X1, Y1, T, C),
			IGraphics::CQuadItem(X1 + W - C, Y1, C, T),
			IGraphics::CQuadItem(X1 + W - T, Y1, T, C),
			IGraphics::CQuadItem(X1, Y1 + H - T, C, T),
			IGraphics::CQuadItem(X1, Y1 + H - C, T, C),
			IGraphics::CQuadItem(X1 + W - C, Y1 + H - T, C, T),
			IGraphics::CQuadItem(X1 + W - T, Y1 + H - C, T, C),
		};
		Graphics()->QuadsDrawTL(Corners, 8);
	}
	else
	{
		// 4 стороны прямоугольника
		IGraphics::CQuadItem Sides[4] = {
			IGraphics::CQuadItem(X1, Y1, W, T),
			IGraphics::CQuadItem(X1, Y1 + H - T, W, T),
			IGraphics::CQuadItem(X1, Y1, T, H),
			IGraphics::CQuadItem(X1 + W - T, Y1, T, H),
		};
		Graphics()->QuadsDrawTL(Sides, 4);

		// Яркие уголки
		ColorRGBA Bright = Color;
		Bright.a = 1.0f;
		Graphics()->SetColor(Bright);
		const float C = S * 0.35f;
		IGraphics::CQuadItem Corners[8] = {
			IGraphics::CQuadItem(X1, Y1, C, T + 0.8f),
			IGraphics::CQuadItem(X1, Y1, T + 0.8f, C),
			IGraphics::CQuadItem(X1 + W - C, Y1, C, T + 0.8f),
			IGraphics::CQuadItem(X1 + W - T - 0.8f, Y1, T + 0.8f, C),
			IGraphics::CQuadItem(X1, Y1 + H - T - 0.8f, C, T + 0.8f),
			IGraphics::CQuadItem(X1, Y1 + H - C, T + 0.8f, C),
			IGraphics::CQuadItem(X1 + W - C, Y1 + H - T - 0.8f, C, T + 0.8f),
			IGraphics::CQuadItem(X1 + W - T - 0.8f, Y1 + H - C, T + 0.8f, C),
		};
		Graphics()->QuadsDrawTL(Corners, 8);
	}

	// Для активной цели аимбота добавляем золотистый крестик-прицел в центре тишки
	if(IsNearest)
	{
		Graphics()->SetColor(ColorRGBA(1.0f, 1.0f, 0.35f, 0.95f));
		IGraphics::CQuadItem Reticle[2] = {
			IGraphics::CQuadItem(WorldPos.x - 5.0f, WorldPos.y - 1.0f, 10.0f, 2.0f),
			IGraphics::CQuadItem(WorldPos.x - 1.0f, WorldPos.y - 5.0f, 2.0f, 10.0f),
		};
		Graphics()->QuadsDrawTL(Reticle, 2);
	}

	Graphics()->QuadsEnd();
}

// ── DrawHUD ───────────────────────────────────────────────────────────────────

void CYoloOverlay::DrawHUD(int Count, int VisibleCount) const
{
	const CScreenRect OldScreen = Graphics()->GetScreen();
	Graphics()->MapScreenToInterface(GameClient()->m_Camera.m_Center.x,
	                                 GameClient()->m_Camera.m_Center.y);

	float CurrentY = 5.0f;

	if(m_Mode != 0)
	{
		const char *pModeStr = (m_Mode == 2) ? "[YOLO AIMBOT]" : "[YOLO DETECT]";
		char aBuf[96];
		str_format(aBuf, sizeof(aBuf), "%s  tees: %d (in LOS: %d)", pModeStr, Count, VisibleCount);

		const ColorRGBA HudColor = (m_Mode == 2)
			? ColorRGBA(1.0f, 0.25f, 0.25f, 1.0f)
			: ColorRGBA(0.15f, 1.0f, 0.35f, 1.0f);

		TextRender()->TextColor(HudColor);
		TextRender()->Text(5.0f, CurrentY, 12.0f, aBuf, -1.0f);
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
		CurrentY += 15.0f;
	}

	if(m_BlockBotEnabled)
	{
		char aBotBuf[160];
		str_format(aBotBuf, sizeof(aBotBuf), "[BLOCK BOT 25Hz: %s]", m_pBotStrategyStr ? m_pBotStrategyStr : "АКТИВЕН");
		TextRender()->TextColor(ColorRGBA(1.0f, 0.55f, 0.1f, 1.0f));
		TextRender()->Text(5.0f, CurrentY, 12.0f, aBotBuf, -1.0f);
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
		CurrentY += 15.0f;
	}

	if(GameClient()->m_DummyRescueActive)
	{
		TextRender()->TextColor(ColorRGBA(1.0f, 0.85f, 0.1f, 1.0f));
		TextRender()->Text(5.0f, CurrentY, 12.0f, "[DUMMY HELPER: RESCUING YOU!]", -1.0f);
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
		CurrentY += 15.0f;
	}

	Graphics()->MapScreen(OldScreen);
}

// ── IsHazard ──────────────────────────────────────────────────────────────────

bool CYoloOverlay::IsHazard(float x, float y) const
{
	int PureIdx = Collision()->GetPureMapIndex(x, y);
	if(PureIdx < 0)
		return false;
	int Tile = Collision()->GetTileIndex(PureIdx);
	int FrontTile = Collision()->GetFrontTileIndex(PureIdx);

	if(Tile == TILE_FREEZE || Tile == TILE_DFREEZE || Tile == TILE_DEATH ||
	   (Tile >= TILE_LFREEZE && Tile <= TILE_LFREEZE + 3))
		return true;
	if(FrontTile == TILE_FREEZE || FrontTile == TILE_DFREEZE || FrontTile == TILE_DEATH ||
	   (FrontTile >= TILE_LFREEZE && FrontTile <= TILE_LFREEZE + 3))
		return true;

	return false;
}

// ── DoAimAssist ───────────────────────────────────────────────────────────────

void CYoloOverlay::DoAimAssist(const std::vector<SDetectedTee> &Tees)
{
	const int LocalId = GameClient()->m_Snap.m_LocalClientId;
	if(LocalId < 0)
	{
		m_NearestClientId = -1;
		return;
	}

	const vec2 LocalPos = GameClient()->m_aClients[LocalId].m_RenderPos;

	// Приоритетная выборка цели:
	// Приоритет 1: Игроки без преграды стены (Clear LOS) И (не зафриженные ИЛИ в сейф/анфриз зоне)
	// Приоритет 2: Игроки без преграды стены (даже если зафрижены)
	// Цели за стеной (m_BlockedByWall == true) ПОЛНОСТЬЮ ИСКЛЮЧАЮТСЯ из автонаведения!

	float BestDist = 1e9f;
	const SDetectedTee *pBest = nullptr;

	// Проход 1: Ищем ближайшего активного / способного разморозиться игрока в прямой видимости
	for(const auto &Tee : Tees)
	{
		if(Tee.m_ClientId == LocalId || !Tee.m_IsEnemy)
			continue;

		if(Tee.m_BlockedByWall)
			continue; // За стеной — не наводимся!

		if(!Tee.m_CanUnfreezeOrActive)
			continue; // Пропускаем застрявших во фризе на первом проходе

		const float Dist = distance(LocalPos, Tee.m_WorldPos);
		if(Dist < BestDist)
		{
			BestDist = Dist;
			pBest = &Tee;
		}
	}

	// Проход 2: Если активных нет в видимости, берем ближайшего во фризе, но только если он НЕ за стеной
	if(!pBest)
	{
		BestDist = 1e9f;
		for(const auto &Tee : Tees)
		{
			if(Tee.m_ClientId == LocalId || !Tee.m_IsEnemy)
				continue;

			if(Tee.m_BlockedByWall)
				continue; // За стеной — не наводимся!

			const float Dist = distance(LocalPos, Tee.m_WorldPos);
			if(Dist < BestDist)
			{
				BestDist = Dist;
				pBest = &Tee;
			}
		}
	}

	if(!pBest)
	{
		m_NearestClientId = -1;
		return;
	}

	m_NearestClientId = pBest->m_ClientId;

	// Точное векторное направление к тишке
	const vec2 TargetDir = pBest->m_WorldPos - LocalPos;

	vec2 &MousePos = GameClient()->m_Controls.m_aMousePos[g_Config.m_ClDummy];

	if(m_AimSmoothing >= 0.95f)
	{
		// Мгновенный снап прямо в центр тишки
		MousePos = TargetDir;
	}
	else
	{
		// Плавное быстрое наведение
		MousePos = mix(MousePos, TargetDir, m_AimSmoothing);
	}

	// Устанавливаем целевую позицию курсора прямо на тишку в мировых координатах
	GameClient()->m_Controls.m_aTargetPos[g_Config.m_ClDummy] = pBest->m_WorldPos;
}

// ── ScanArenaFreezes ──────────────────────────────────────────────────────────

void CYoloOverlay::ScanArenaFreezes(vec2 Pos, float &OutLeftDist, float &OutRightDist, float &OutUpDist) const
{
	OutLeftDist = 9999.0f;
	OutRightDist = 9999.0f;
	OutUpDist = 9999.0f;

	if(!Collision())
		return;

	// Сканируем влево по горизонтали до 800 px (25 тайлов)
	for(float dx = 16.0f; dx <= 800.0f; dx += 16.0f)
	{
		const float CheckX = Pos.x - dx;
		if(IsHazard(CheckX, Pos.y) || IsHazard(CheckX, Pos.y - 14.0f) || IsHazard(CheckX, Pos.y + 14.0f))
		{
			OutLeftDist = dx;
			break;
		}
		// Твердая стена преграждает путь раньше, чем фриз
		if(Collision()->CheckPoint(CheckX, Pos.y) && !IsHazard(CheckX, Pos.y))
		{
			break;
		}
	}

	// Сканируем вправо по горизонтали до 800 px
	for(float dx = 16.0f; dx <= 800.0f; dx += 16.0f)
	{
		const float CheckX = Pos.x + dx;
		if(IsHazard(CheckX, Pos.y) || IsHazard(CheckX, Pos.y - 14.0f) || IsHazard(CheckX, Pos.y + 14.0f))
		{
			OutRightDist = dx;
			break;
		}
		if(Collision()->CheckPoint(CheckX, Pos.y) && !IsHazard(CheckX, Pos.y))
		{
			break;
		}
	}

	// Сканируем вверх (потолочный фриз) до 600 px
	for(float dy = 16.0f; dy <= 600.0f; dy += 16.0f)
	{
		const float CheckY = Pos.y - dy;
		if(IsHazard(Pos.x, CheckY) || IsHazard(Pos.x - 14.0f, CheckY) || IsHazard(Pos.x + 14.0f, CheckY))
		{
			OutUpDist = dy;
			break;
		}
		if(Collision()->CheckPoint(Pos.x, CheckY) && !IsHazard(Pos.x, CheckY))
		{
			break;
		}
	}
}

// ── UpdateBlockBot ────────────────────────────────────────────────────────────

void CYoloOverlay::UpdateBlockBot()
{
	if(!m_BlockBotEnabled)
		return;

	if(Client()->State() != IClient::STATE_ONLINE)
		return;

	const int LocalId = GameClient()->m_Snap.m_LocalClientId;
	if(LocalId < 0 || !GameClient()->m_Snap.m_pLocalCharacter)
		return;

	m_BlockBotTickCounter++;

	// Обновление огня: переключаем фазу счетчика огня для корректного удара
	if(m_BotFire)
	{
		if((m_BotFireCounter & 1) == 0)
			m_BotFireCounter++;
	}
	else
	{
		if((m_BotFireCounter & 1) != 0)
			m_BotFireCounter++;
	}

	// Бот оценивает обстановку ровно 25 раз в секунду (каждые 2 тика при частоте DDNet 50 Гц)
	if(m_BlockBotTickCounter % 2 != 0)
		return;

	vec2 LocalPos = GameClient()->m_PredictedChar.m_Pos;
	if(LocalPos == vec2(0.0f, 0.0f))
		LocalPos = GameClient()->m_aClients[LocalId].m_RenderPos;

	const vec2 LocalVel = vec2(GameClient()->m_Snap.m_pLocalCharacter->m_VelX / 256.0f,
	                           GameClient()->m_Snap.m_pLocalCharacter->m_VelY / 256.0f);

	std::vector<SDetectedTee> Tees;
	CollectTees(Tees);

	// Поиск лучшего соперника для дуэли
	const SDetectedTee *pBest = nullptr;
	float BestDist = 1e9f;

	// Приоритет 1: активные соперники в прямой видимости
	for(const auto &Tee : Tees)
	{
		if(Tee.m_ClientId == LocalId || !Tee.m_IsEnemy)
			continue;
		if(Tee.m_BlockedByWall)
			continue;
		if(!Tee.m_CanUnfreezeOrActive)
			continue;

		const float Dist = distance(LocalPos, Tee.m_WorldPos);
		if(Dist < BestDist)
		{
			BestDist = Dist;
			pBest = &Tee;
		}
	}

	// Приоритет 2: любые незамороженные соперники
	if(!pBest)
	{
		BestDist = 1e9f;
		for(const auto &Tee : Tees)
		{
			if(Tee.m_ClientId == LocalId || !Tee.m_IsEnemy)
				continue;
			if(Tee.m_BlockedByWall)
				continue;

			const float Dist = distance(LocalPos, Tee.m_WorldPos);
			if(Dist < BestDist)
			{
				BestDist = Dist;
				pBest = &Tee;
			}
		}
	}

	if(!pBest)
	{
		m_BotDirection = 0;
		m_BotJump = 0;
		m_BotHook = 0;
		m_BotFire = 0;
		m_pBotStrategyStr = "Ожидание соперника";
		return;
	}

	const int OppId = pBest->m_ClientId;
	const vec2 OppPos = pBest->m_WorldPos;
	const auto &OppChar = GameClient()->m_Snap.m_aCharacters[OppId].m_Cur;
	const vec2 OppVel = vec2(OppChar.m_VelX / 256.0f, OppChar.m_VelY / 256.0f);
	const bool OppHasAirJump = pBest->m_HasAirJump;
	const float Dist = distance(LocalPos, OppPos);
	const vec2 Diff = OppPos - LocalPos;

	// Сканируем фриз вокруг бота и вокруг соперника
	float MyLeftFreeze, MyRightFreeze, MyUpFreeze;
	ScanArenaFreezes(LocalPos, MyLeftFreeze, MyRightFreeze, MyUpFreeze);

	float OppLeftFreeze, OppRightFreeze, OppUpFreeze;
	ScanArenaFreezes(OppPos, OppLeftFreeze, OppRightFreeze, OppUpFreeze);

	const bool FreezeOnLeft = (OppLeftFreeze < OppRightFreeze);
	const float FreezeSideDirX = FreezeOnLeft ? -1.0f : 1.0f;

	// Сброс тактических действий по умолчанию
	m_BotDirection = 0;
	m_BotJump = 0;
	m_BotHook = 0;
	m_BotFire = 0;
	m_BotWantedWeapon = 1; // Всегда молоток (WEAPON_HAMMER + 1)
	m_BotAimDir = Diff;
	m_BotAimPos = OppPos;

	// ── ТАКТИКА 1: БУСТ-ДЖАМП В ПОТОЛОК ────────────────────────────────────────
	// "Затем игрок А предугадает прыжок игрока Б и ударит хаммером прямо после прыжка
	//  тем самым активировав буст джамп у игрока Б, который в свою очередь не ожидая ничего улетит в потолок."
	if(OppUpFreeze < 320.0f && Dist <= 65.0f && (OppVel.y < -1.5f || (OppPos.y < LocalPos.y && OppVel.y < 0.5f)))
	{
		m_BotFire = 1;
		m_BotAimDir = vec2(Diff.x * 0.2f, -100.0f); // Бьем строго снизу вверх!
		m_BotAimPos = OppPos;
		if(Collision()->IsOnGround(LocalPos, 14.0f))
			m_BotJump = 1; // Подпрыгиваем чтобы усилить вертикальный импульс
		m_pBotStrategyStr = "БУСТ-ДЖАМП В ПОТОЛОК";
	}
	// ── ТАКТИКА 2: НАКАЗАНИЕ ЗА СТРЕЙФ (УСКОРЕНИЕ В БОКОВОЙ ФРИЗ) ─────────────
	// "когда он знает что игрок Б будет зажимать вправо, он напрыгнет на него и начнет бить хаммером
	//  ускоряя игрока Б, а тот от неожиданности улетит в боковой фриз на большой скорости"
	else if(OppVel.x > 2.5f && OppRightFreeze < 360.0f && Diff.x > -15.0f)
	{
		// Противник зажал вправо в сторону правого фриза, и мы слева/сзади него
		m_BotDirection = 1;
		m_BotAimDir = vec2(100.0f, Diff.y * 0.5f);
		m_BotAimPos = OppPos;

		if(Dist <= 58.0f)
		{
			m_BotFire = 1; // Удар молотком в спину ускоряет его во фриз на полной скорости!
			m_pBotStrategyStr = "НАКАЗАНИЕ ЗА СТРЕЙФ: БУСТ ВПРАВО ВО ФРИЗ";
		}
		else
		{
			if(Dist > 90.0f && Dist <= 360.0f)
				m_BotHook = 1; // Подтягиваем к себе/нагоняем
			m_pBotStrategyStr = "ПОГОНЯ СЗАДИ ЗА СТРЕЙФОМ ВПРАВО";
		}
	}
	else if(OppVel.x < -2.5f && OppLeftFreeze < 360.0f && Diff.x < 15.0f)
	{
		// Противник зажал влево в сторону левого фриза, и мы справа/сзади него
		m_BotDirection = -1;
		m_BotAimDir = vec2(-100.0f, Diff.y * 0.5f);
		m_BotAimPos = OppPos;

		if(Dist <= 58.0f)
		{
			m_BotFire = 1; // Удар молотком в спину ускоряет его во фриз!
			m_pBotStrategyStr = "НАКАЗАНИЕ ЗА СТРЕЙФ: БУСТ ВЛЕВО ВО ФРИЗ";
		}
		else
		{
			if(Dist > 90.0f && Dist <= 360.0f)
				m_BotHook = 1;
			m_pBotStrategyStr = "ПОГОНЯ СЗАДИ ЗА СТРЕЙФОМ ВЛЕВО";
		}
	}
	// ── ТАКТИКА 3: КОНТРОЛЬ БЕЗ ДЖАМПА (РЕХУКЕР / ИГРА ОТ ЧУЖОЙ ОШИБКИ) ───────
	// "ты научился использовать чужие невыгодные позиции и играть от них...
	//  у противника нет доп джампа - он беспомощен в воздухе!"
	else if(!OppHasAirJump)
	{
		if(Dist <= 55.0f)
		{
			// Поздний хаммер в упор: выбиваем в сторону ближайшего фриза!
			m_BotFire = 1;
			m_BotAimDir = vec2(FreezeSideDirX * 100.0f, (OppUpFreeze < 160.0f) ? -60.0f : Diff.y);
			m_BotAimPos = OppPos;
			m_pBotStrategyStr = "КОНТРОЛЬ: ХАММЕР В УПОР (НЕТ ДЖАМПА)";
		}
		else
		{
			// Агрессивно хукаем и тянем во фриз!
			m_BotHook = 1;
			m_BotAimPos = OppPos + OppVel * 1.5f;
			m_BotAimDir = m_BotAimPos - LocalPos;

			// Позиционируемся так, чтобы оттаскивать соперника во фриз
			m_BotDirection = (FreezeOnLeft ? -1 : 1);
			if(Dist > 120.0f)
				m_BotDirection = (Diff.x > 0) ? 1 : -1;

			m_pBotStrategyStr = "КОНТРОЛЬ: АГРЕССИВНЫЙ ХУК (НЕТ ДЖАМПА)";
		}
	}
	// ── ТАКТИКА 4: ПОЗДНИЙ ХАММЕР (УДАР В УПОР) ───────────────────────────────
	// "Тайминги каждого из элементов... нажимаю хаммер точнее... плотность мувов"
	else if(Dist <= 54.0f)
	{
		m_BotFire = 1;
		m_BotAimDir = vec2(FreezeSideDirX * 100.0f, (OppUpFreeze < 180.0f) ? -60.0f : Diff.y);
		m_BotAimPos = OppPos;
		m_BotDirection = (Diff.x > 0) ? 1 : -1;
		m_pBotStrategyStr = "ПОЗДНИЙ ХАММЕР (ТОЧНЫЙ УДАР В УПОР)";
	}
	// ── ТАКТИКА 5: ПРОВОКАЦИЯ, БАЙТ ДЖАМПА И УДЕРЖАНИЕ ДИСТАНЦИИ ─────────────
	// "Чаще провоцируешь или наказываешь? Любишь давление или контроль?"
	else
	{
		if(Dist > 160.0f)
		{
			// Сокращаем дистанцию до рабочей
			m_BotDirection = (Diff.x > 0) ? 1 : -1;
			if(Collision()->CheckPoint(LocalPos.x + m_BotDirection * 24.0f, LocalPos.y))
				m_BotJump = 1; // Перепрыгиваем препятствия

			if(Dist <= 360.0f)
			{
				m_BotHook = 1;
				m_BotAimPos = OppPos + OppVel * 1.2f;
				m_BotAimDir = m_BotAimPos - LocalPos;
			}
			m_pBotStrategyStr = "СОКРАЩЕНИЕ ДИСТАНЦИИ";
		}
		else
		{
			// Рабочая дистанция 60-140 px: байт джампа коротким тычком хука
			if((m_BlockBotTickCounter % 16) < 4)
			{
				m_BotHook = 1; // Провокационный тычок хуком
				m_pBotStrategyStr = "ПРОВОКАЦИЯ: ТЫЧОК ХУКОМ (БАЙТ ДЖАМПА)";
			}
			else
			{
				m_BotHook = 0; // Отпускаем, чтобы не притянуть себя в невыгодную позицию
				m_pBotStrategyStr = "КОНТРОЛЬ ДИСТАНЦИИ И ОЖИДАНИЕ";
			}

			// Удерживаем позицию между центром и оппонентом
			if(Dist < 80.0f && Diff.x * FreezeSideDirX < 0)
			{
				// Если оппонент лезет под нас со стороны фриза — немного разрываем дистанцию
				m_BotDirection = (Diff.x > 0) ? -1 : 1;
			}
			else
			{
				m_BotDirection = (Diff.x > 0) ? 1 : -1;
			}
		}
	}

	// ── САМОСОХРАНЕНИЕ БОТА: ЗАЩИТА ОТ ПАДЕНИЯ И ВХОДА ВО ФРИЗ ────────────────
	const bool DangerLeft = (MyLeftFreeze < 60.0f);
	const bool DangerRight = (MyRightFreeze < 60.0f);
	const bool PitLeft = IsHazard(LocalPos.x - 32.0f, LocalPos.y + 36.0f);
	const bool PitRight = IsHazard(LocalPos.x + 32.0f, LocalPos.y + 36.0f);

	if(m_BotDirection < 0 && (DangerLeft || PitLeft))
	{
		m_BotDirection = 0;
		if(LocalVel.x < -2.0f)
			m_BotDirection = 1; // Активное торможение
		if(Dist < 70.0f)
			m_BotJump = 1;
	}
	else if(m_BotDirection > 0 && (DangerRight || PitRight))
	{
		m_BotDirection = 0;
		if(LocalVel.x > 2.0f)
			m_BotDirection = -1; // Активное торможение
		if(Dist < 70.0f)
			m_BotJump = 1;
	}
}

// ── ApplyBlockBotInput ────────────────────────────────────────────────────────

void CYoloOverlay::ApplyBlockBotInput(int *pData)
{
	if(!m_BlockBotEnabled || !pData)
		return;

	CNetObj_PlayerInput *pInput = reinterpret_cast<CNetObj_PlayerInput *>(pData);

	pInput->m_Direction = m_BotDirection;
	pInput->m_Jump = m_BotJump;
	pInput->m_Hook = m_BotHook;
	if(m_BotAimDir.x != 0.0f || m_BotAimDir.y != 0.0f)
	{
		pInput->m_TargetX = static_cast<int>(m_BotAimDir.x);
		pInput->m_TargetY = static_cast<int>(m_BotAimDir.y);
	}

	pInput->m_Fire = m_BotFireCounter;
	pInput->m_WantedWeapon = m_BotWantedWeapon;

	// Синхронизируем также локальные структуры контролов
	auto &Inp = GameClient()->m_Controls.m_aInputData[g_Config.m_ClDummy];
	Inp.m_Direction = m_BotDirection;
	Inp.m_Jump = m_BotJump;
	Inp.m_Hook = m_BotHook;
	if(m_BotAimDir.x != 0.0f || m_BotAimDir.y != 0.0f)
	{
		Inp.m_TargetX = static_cast<int>(m_BotAimDir.x);
		Inp.m_TargetY = static_cast<int>(m_BotAimDir.y);
		GameClient()->m_Controls.m_aMousePos[g_Config.m_ClDummy] = m_BotAimDir;
		GameClient()->m_Controls.m_aTargetPos[g_Config.m_ClDummy] = m_BotAimPos;
	}
	Inp.m_Fire = m_BotFireCounter;
	Inp.m_WantedWeapon = m_BotWantedWeapon;
}

// ── OnConsoleInit ─────────────────────────────────────────────────────────────

void CYoloOverlay::OnConsoleInit()
{
	Console()->Register("cl_yolo_mode", "i[mode]",
		CFGFLAG_CLIENT, ConYoloMode, this,
		"YOLO overlay: 0=off, 1=detect boxes, 2=detect+aimbot");

	Console()->Register("cl_yolo_color", "i[r]i[g]i[b]i[a]",
		CFGFLAG_CLIENT, ConYoloColor, this,
		"Set YOLO box color RGBA (0-255 each)");

	Console()->Register("cl_yolo_size", "r[size]",
		CFGFLAG_CLIENT, ConYoloSize, this,
		"Set YOLO box half-size in game units (default 24)");

	Console()->Register("cl_yolo_aim_speed", "r[speed]",
		CFGFLAG_CLIENT, ConYoloAimSpeed, this,
		"Set YOLO aimbot speed (0.1 = smooth, 1.0 = instant snap)");

	Console()->Register("cl_dummy_helper", "i[on]",
		CFGFLAG_CLIENT, ConDummyHelper, this,
		"Enable auto-rescue dummy helper (0=off, 1=on)");

	Console()->Register("cl_block_bot", "i[on]",
		CFGFLAG_CLIENT, ConBlockBot, this,
		"Autonomous Block 1v1 Bot (25 Hz tactical AI): 0=off, 1=on");
}

void CYoloOverlay::ConYoloMode(IConsole::IResult *pResult, void *pUserData)
{
	auto *pSelf = static_cast<CYoloOverlay *>(pUserData);
	pSelf->m_Mode = std::clamp(pResult->GetInteger(0), 0, 2);

	const char *apModes[] = {"ВЫКЛ", "DETECT", "AIMBOT"};
	dbg_msg("yolo", "Mode set to: %s", apModes[pSelf->m_Mode]);
}

void CYoloOverlay::ConYoloColor(IConsole::IResult *pResult, void *pUserData)
{
	auto *pSelf = static_cast<CYoloOverlay *>(pUserData);
	pSelf->m_BoxColor = ColorRGBA(
		pResult->GetInteger(0) / 255.0f,
		pResult->GetInteger(1) / 255.0f,
		pResult->GetInteger(2) / 255.0f,
		pResult->GetInteger(3) / 255.0f);
}

void CYoloOverlay::ConYoloSize(IConsole::IResult *pResult, void *pUserData)
{
	auto *pSelf = static_cast<CYoloOverlay *>(pUserData);
	pSelf->m_BoxHalfSize = std::clamp(pResult->GetFloat(0), 10.0f, 100.0f);
	dbg_msg("yolo", "Box size set to: %.1f", pSelf->m_BoxHalfSize);
}

void CYoloOverlay::ConYoloAimSpeed(IConsole::IResult *pResult, void *pUserData)
{
	auto *pSelf = static_cast<CYoloOverlay *>(pUserData);
	pSelf->m_AimSmoothing = std::clamp(pResult->GetFloat(0), 0.05f, 1.0f);
	dbg_msg("yolo", "Aim speed set to: %.2f", pSelf->m_AimSmoothing);
}

void CYoloOverlay::ConDummyHelper(IConsole::IResult *pResult, void *pUserData)
{
	auto *pSelf = static_cast<CYoloOverlay *>(pUserData);
	pSelf->GameClient()->m_DummyHelperEnabled = (pResult->GetInteger(0) != 0);
	dbg_msg("dummy_helper", "Dummy rescue helper: %s",
		pSelf->GameClient()->m_DummyHelperEnabled ? "ВКЛЮЧЕН" : "ВЫКЛЮЧЕН");
}

void CYoloOverlay::ConBlockBot(IConsole::IResult *pResult, void *pUserData)
{
	auto *pSelf = static_cast<CYoloOverlay *>(pUserData);
	pSelf->m_BlockBotEnabled = (pResult->GetInteger(0) != 0);
	dbg_msg("block_bot", "Block Bot (25 Hz): %s",
		pSelf->m_BlockBotEnabled ? "ВКЛЮЧЕН" : "ВЫКЛЮЧЕН");
}

// ── OnRender ──────────────────────────────────────────────────────────────────

void CYoloOverlay::OnRender()
{
	// «Болванчики» (фейковые стоящие тишки) из вкладки «Макросы» —
	// рисуем всегда, пока мы на сервере/в демо, независимо от режима YOLO
	if(Client()->State() == IClient::STATE_ONLINE || Client()->State() == IClient::STATE_DEMOPLAYBACK)
	{
		CMacros &Macros = GameClient()->m_Macros;
		for(int i = 0; i < Macros.FakeTeeCount(); i++)
		{
			const CMacros::SFakeTee *pTee = Macros.FakeTee(i);
			if(pTee == nullptr)
				continue;
			const float X = pTee->m_Pos.x;
			const float Y = pTee->m_Pos.y;
			Graphics()->TextureClear();
			Graphics()->QuadsBegin();
			Graphics()->SetColor(0.55f, 0.82f, 1.0f, 0.9f);
			IGraphics::CQuadItem Body[2] = {
				IGraphics::CQuadItem(X - 14.0f, Y - 14.0f, 28.0f, 26.0f),
				IGraphics::CQuadItem(X - 11.0f, Y - 27.0f, 22.0f, 15.0f),
			};
			Graphics()->QuadsDrawTL(Body, 2);
			Graphics()->SetColor(0.08f, 0.12f, 0.2f, 1.0f);
			IGraphics::CQuadItem Eyes[2] = {
				IGraphics::CQuadItem(X - 8.0f, Y - 23.0f, 4.0f, 7.0f),
				IGraphics::CQuadItem(X + 4.0f, Y - 23.0f, 4.0f, 7.0f),
			};
			Graphics()->QuadsDrawTL(Eyes, 2);
			Graphics()->QuadsEnd();
		}
	}

	if(m_Mode == 0 && !m_BlockBotEnabled)
		return;

	if(Client()->State() != IClient::STATE_ONLINE &&
	   Client()->State() != IClient::STATE_DEMOPLAYBACK)
		return;

	std::vector<SDetectedTee> Tees;
	CollectTees(Tees);

	if(m_Mode == 2)
		DoAimAssist(Tees);

	const int LocalId = GameClient()->m_Snap.m_LocalClientId;
	int VisibleCount = 0;

	for(const auto &Tee : Tees)
	{
		if(Tee.m_ClientId == LocalId)
			continue;

		if(!Tee.m_BlockedByWall)
			VisibleCount++;

		const bool IsNearest = (Tee.m_ClientId == m_NearestClientId);

		// Если включен показ рамок (m_Mode != 0)
		if(m_Mode != 0)
		{
			// Цвет рамки по требованию:
			// Зеленый дефолт (когда у противника есть доп джамп)
			// Красный если у противника НЕТ доп джампа!
			ColorRGBA Color;
			if(!Tee.m_HasAirJump)
			{
				Color = ColorRGBA(1.0f, 0.15f, 0.15f, 0.95f); // Красный: нет доп джампа!
			}
			else
			{
				Color = ColorRGBA(0.0f, 1.0f, 0.25f, 0.88f); // Зеленый дефолт: есть доп джамп
			}

			if(Tee.m_BlockedByWall)
			{
				Color.a = 0.45f; // Полупрозрачный сквозь стену
			}

			DrawBox(Tee.m_WorldPos, Color, IsNearest, Tee.m_BlockedByWall);
		}
	}

	// Отрисовка тактической линии бота к цели при активном боте
	if(m_BlockBotEnabled && LocalId >= 0 && (m_BotAimPos.x != 0.0f || m_BotAimPos.y != 0.0f))
	{
		vec2 LocalPos = GameClient()->m_PredictedChar.m_Pos;
		if(LocalPos == vec2(0.0f, 0.0f))
			LocalPos = GameClient()->m_aClients[LocalId].m_RenderPos;

		Graphics()->TextureClear();
		Graphics()->LinesBegin();
		Graphics()->SetColor(ColorRGBA(1.0f, 0.5f, 0.0f, 0.7f)); // Оранжевая тактическая линия наведения
		IGraphics::CLineItem Line(LocalPos.x, LocalPos.y, m_BotAimPos.x, m_BotAimPos.y);
		Graphics()->LinesDraw(&Line, 1);
		Graphics()->LinesEnd();
	}

	DrawHUD(static_cast<int>(Tees.size()), VisibleCount);
}
