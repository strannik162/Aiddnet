/* DDNet YOLO AI Overlay
 * Нативный компонент — рисует прямоугольники над всеми tee
 * с интеллектуальным наведением (aimbot-режим):
 *   - Проверка стен (Line of Sight через Collision()->IntersectLine):
 *     цели за стеной отображаются, но aimbot на них не наводится
 *   - Приоритет целей: активные и выходящие из фриза игроки выбираются первыми,
 *     даже если зафриженный игрок ближе
 *   - Точное и быстрое наведение прямо на тело тишки
 *   - Компактные рамки (аккуратный размер)
 *
 * Управление через консоль DDNet (~):
 *   cl_yolo_mode 0|1|2        — 0=выкл, 1=только боксы, 2=боксы + aimbot
 *   cl_yolo_size <размер>     — полуразмер рамки (по умолчанию 24)
 *   cl_yolo_aim_speed <0-1>   — скорость наведения (1.0 = мгновенный снеп)
 *   cl_yolo_color R G B A     — цвет рамок (0-255)
 *   cl_dummy_helper 0|1       — авто-спасатель дамми
 */

#ifndef GAME_CLIENT_COMPONENTS_YOLO_OVERLAY_H
#define GAME_CLIENT_COMPONENTS_YOLO_OVERLAY_H

#include <base/color.h>
#include <base/vmath.h>

#include <engine/console.h>

#include <game/client/component.h>

#include <vector>

class CYoloOverlay : public CComponent
{
public:
	struct SDetectedTee
	{
		int m_ClientId;
		vec2 m_WorldPos;
		bool m_IsEnemy;
		bool m_BlockedByWall;       // Есть ли стена между нами и тишкой
		bool m_IsFrozen;            // Зафрижен ли игрок
		bool m_CanUnfreezeOrActive; // Не во фризе ИЛИ в сейф-зоне / разморозке
		bool m_HasAirJump;          // Есть ли доп джамп (double jump)
	};

private:
	// Настройки
	int m_Mode = 0;
	ColorRGBA m_BoxColor = {0.0f, 1.0f, 0.2f, 0.85f};           // Зеленый для открытых
	ColorRGBA m_WallColor = {1.0f, 0.7f, 0.0f, 0.55f};          // Желтый/полупрозрачный для тех, кто за стеной
	ColorRGBA m_NearestColor = {1.0f, 0.2f, 0.2f, 1.0f};        // Красный для активной цели
	ColorRGBA m_FrozenColor = {0.3f, 0.7f, 1.0f, 0.75f};        // Голубой для зафриженных

	float m_BoxHalfSize = 24.0f;    // Компактный размер бокса (под размер тишки 64x64)
	float m_AimSmoothing = 1.0f;    // 1.0 = мгновенный снап прямо на тишку

	// Состояние
	int m_NearestClientId = -1;

	// Вспомогательные методы
	void CollectTees(std::vector<SDetectedTee> &Out) const;
	void DrawBox(vec2 WorldPos, ColorRGBA Color, bool IsNearest, bool BlockedByWall) const;
	void DrawHUD(int Count, int VisibleCount) const;
	void DoAimAssist(const std::vector<SDetectedTee> &Tees);

	bool IsHazard(float x, float y) const;

	// Автономный бот для режима Блок (25 Гц)
	bool m_BlockBotEnabled = false;
	int m_BlockBotTickCounter = 0;
	int m_BotDirection = 0;
	int m_BotJump = 0;
	int m_BotHook = 0;
	int m_BotFire = 0;
	int m_BotFireCounter = 0;
	int m_BotWantedWeapon = 1; // WEAPON_HAMMER + 1
	vec2 m_BotAimDir = vec2(0, 0);
	vec2 m_BotAimPos = vec2(0, 0);
	const char *m_pBotStrategyStr = "Ожидание";

	void ScanArenaFreezes(vec2 Pos, float &OutLeftDist, float &OutRightDist, float &OutUpDist) const;
	void UpdateBlockBot();

	// Консольные команды
	static void ConYoloMode(IConsole::IResult *pResult, void *pUserData);
	static void ConYoloColor(IConsole::IResult *pResult, void *pUserData);
	static void ConYoloSize(IConsole::IResult *pResult, void *pUserData);
	static void ConYoloAimSpeed(IConsole::IResult *pResult, void *pUserData);
	static void ConDummyHelper(IConsole::IResult *pResult, void *pUserData);
	static void ConBlockBot(IConsole::IResult *pResult, void *pUserData);

public:
	int Sizeof() const override { return sizeof(*this); }
	void OnConsoleInit() override;
	void OnRender() override;

	void ApplyBlockBotInput(int *pData);
	bool IsBlockBotActive() const { return m_BlockBotEnabled; }
	void UpdateBlockBotInput() { UpdateBlockBot(); }
};

#endif // GAME_CLIENT_COMPONENTS_YOLO_OVERLAY_H
