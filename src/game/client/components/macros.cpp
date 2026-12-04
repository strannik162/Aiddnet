#include "macros.h"

#include <base/hash.h>
#include <base/io.h>
#include <base/math.h>
#include <base/mem.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/map.h>
#include <engine/shared/config.h>
#include <engine/storage.h>

#include <game/client/gameclient.h>
#include <game/collision.h>
#include <game/mapitems.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <queue>
#include <set>
#include <unordered_map>
#include <utility>

static const char *const MACRO_FOLDER = "macros";
static const char *const MACRO_EXTENSION = ".ddmacro";
static const char *const MACRO_MAGIC = "DDM1";

static constexpr int MACRO_FORMAT_VERSION = 3;
static constexpr int MACRO_FORMAT_VERSION_LEGACY = 2;
static constexpr int MACRO_MAP_NAME_SIZE = 64;
static constexpr int MACRO_MAP_SHA_SIZE = 65;
static constexpr int MACRO_DISPLAY_SIZE = 64;

static_assert(sizeof(CNetObj_PlayerInput) == sizeof(int) * 10, "macro frame layout must match CNetObj_PlayerInput");

// ── Кодирование тайла в ключ A* ────────────────────────────────────────────────
static int64_t BotTileKey(int Tx, int Ty)
{
	return ((int64_t)(uint32_t)Ty << 32) | (int64_t)(uint32_t)Tx;
}
static int BotKeyTx(int64_t Key) { return (int)(Key & 0xffffffff); }
static int BotKeyTy(int64_t Key) { return (int)(Key >> 32); }

// ── Состояние A*-поиска ────────────────────────────────────────────────────────
struct CMacros::SBotSearch
{
	struct SNode
	{
		int m_G = 0;
		int64_t m_Parent = -1;
		unsigned char m_State = 0; // 1 = open, 2 = closed
		unsigned char m_EdgeKind = 0; // 0 = движение, 1 = прилёт хуком
		int m_HookTx = 0;
		int m_HookTy = 0;
	};

	vec2 m_To = vec2(0.0f, 0.0f);
	int m_TargetX = 0;
	int m_TargetY = 0;
	int m_RecoverIndex = -1;
	int m_Expanded = 0;
	bool m_Done = false;
	bool m_Found = false;
	// область поиска (Дейкстра по региону вокруг старта и цели)
	int m_MinX = 0, m_MaxX = 0, m_MinY = 0, m_MaxY = 0;
	std::unordered_map<int64_t, SNode> m_Nodes;
	std::priority_queue<std::pair<int, int64_t>, std::vector<std::pair<int, int64_t>>, std::greater<std::pair<int, int64_t>>> m_Open;
	std::vector<vec2> m_Waypoints;
	std::vector<unsigned char> m_WayKinds;
	int m_WayIndex = 0;
	int m_HookHold = 0;
	int m_ClimbTicks = 0;
};

CMacros::CMacros()
{
	str_copy(m_aStatus, "Готов", sizeof(m_aStatus));
}

CMacros::~CMacros() = default;

void CMacros::OnConsoleInit()
{
	IConsole *pConsole = Console();
	pConsole->Register("macro_record", "", CFGFLAG_CLIENT, ConRecord, this, "Начать запись макроса");
	pConsole->Register("macro_stop", "", CFGFLAG_CLIENT, ConStop, this, "Остановить запись или воспроизведение");
	pConsole->Register("macro_play", "", CFGFLAG_CLIENT, ConPlay, this, "Воспроизвести макрос с начала");
	pConsole->Register("macro_sync", "", CFGFLAG_CLIENT, ConSync, this, "Продолжить с ближайшего кадра маршрута");
	pConsole->Register("macro_save", "?s[name]", CFGFLAG_CLIENT, ConSave, this, "Сохранить записанный макрос");
	pConsole->Register("macro_load", "s[name]", CFGFLAG_CLIENT, ConLoad, this, "Загрузить макрос");
	pConsole->Register("macro_list", "", CFGFLAG_CLIENT, ConList, this, "Показать список макросов");
	pConsole->Register("macro_delete", "s[name]", CFGFLAG_CLIENT, ConDelete, this, "Удалить макрос");
	pConsole->Register("macro_loop", "?i[0|1]", CFGFLAG_CLIENT, ConLoop, this, "Зациклить воспроизведение");
	pConsole->Register("macro_autosync", "?i[0|1]", CFGFLAG_CLIENT, ConAutoSync, this, "Подхватывать ближайший кадр при рассинхроне");
	pConsole->Register("macro_tolerance", "i[8-2048]", CFGFLAG_CLIENT, ConTolerance, this, "Порог рассинхрона в юнитах");
	pConsole->Register("macro_bot", "?r[x] ?r[y]", CFGFLAG_CLIENT, ConBot, this, "Бот маршрутов: macro_bot [x y] — вкл/выкл; точка = координаты или конец загруженного макроса");
	pConsole->Register("macro_bot_dest", "?r[x] ?r[y]", CFGFLAG_CLIENT, ConBotDest, this, "Задать точку назначения бота");
	pConsole->Register("macro_bot_radius", "?i[r]", CFGFLAG_CLIENT, ConBotRadius, this, "Радиус прибытия бота в юнитах (по умолчанию 96)");
	pConsole->Register("macro_bot_loop", "?i[0|1]", CFGFLAG_CLIENT, ConBotLoop, this, "После прибытия идти к точке другим маршрутом по кругу");
	pConsole->Register("macro_bot_paths", "", CFGFLAG_CLIENT, ConBotPaths, this, "Список маршрутов бота к точке назначения");
	pConsole->Register("macro_folder", "", CFGFLAG_CLIENT, ConFolder, this, "Показать и открыть папку с сохранёнными макросами");
	pConsole->Register("macro_bot_reset", "?i[0|1]", CFGFLAG_CLIENT, ConBotReset, this, "Авторесет бота при сбитии/смерти: респаун и повтор маршрута (по умолчанию вкл)");
	pConsole->Register("macro_bot_reset_dist", "?i[units]", CFGFLAG_CLIENT, ConBotResetDist, this, "Отклонение от маршрута, после которого бот делает ресет (по умолчанию 96)");
	pConsole->Register("macro_farm_clear", "", CFGFLAG_CLIENT, ConFarmClear, this, "Очистить все фарм-зоны текущей карты");
	pConsole->Register("fake_tee", "r[x] r[y]", CFGFLAG_CLIENT, ConFakeTee, this, "Спавнить стоящего «болванчика» (фейковую тишку) в координатах");
	pConsole->Register("fake_tee_here", "", CFGFLAG_CLIENT, ConFakeTeeHere, this, "Спавнить «болванчика» в текущей позиции");
	pConsole->Register("fake_tee_clear", "", CFGFLAG_CLIENT, ConFakeTeeClear, this, "Убрать всех «болванчиков»");
}

void CMacros::OnReset()
{
	m_Recording = false;
	m_Playing = false;
	m_PlayPos = 0;
	m_SkipChecks = 0;
	m_LastTick = -1;

	m_BotEnabled = false;
	m_BotState = BOT_OFF;
	m_BotHasDest = false;
	m_BotDest = vec2(0.0f, 0.0f);
	m_BotWaitingRespawn = false;
	m_BotLastResetTime = 0;
	m_vFarmZones.clear();
	m_ChosenFarm = -1;
	m_vBotPaths.clear();
	m_vBotOrder.clear();
	m_BotOrderPos = 0;
	m_BotPathIndex = -1;
	m_aBotPathName[0] = '\0';
	BotClearSearch();
}

void CMacros::Print(const char *pMsg) const
{
	Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "macros", pMsg);
}

void CMacros::SetStatus(const char *pMsg)
{
	str_copy(m_aStatus, pMsg, sizeof(m_aStatus));
}

void CMacros::SetTolerance(int Tolerance)
{
	m_Tolerance = std::clamp(Tolerance, 8, 2048);
	char aBuf[64];
	str_format(aBuf, sizeof(aBuf), "Порог: %d юнитов", m_Tolerance);
	SetStatus(aBuf);
}

void CMacros::Select(const char *pName)
{
	NormalizeName(pName, m_aSelectedName, sizeof(m_aSelectedName));
}

void CMacros::MakePath(const char *pName, char *pBuf, int BufSize)
{
	str_format(pBuf, BufSize, "%s/%s%s", MACRO_FOLDER, pName, MACRO_EXTENSION);
}

void CMacros::SanitizeName(const char *pName, char *pBuf, int BufSize)
{
	int Out = 0;
	for(const char *p = pName; p[0] != '\0' && Out < BufSize - 1; p++)
	{
		const char c = p[0];
		const bool Ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
		pBuf[Out++] = Ok ? c : '_';
	}
	pBuf[Out] = '\0';
	if(Out == 0)
		str_copy(pBuf, "macro", BufSize);
}

void CMacros::NormalizeName(const char *pName, char *pBuf, int BufSize)
{
	const char *pBase = pName;
	if(str_startswith(pBase, "macros/"))
		pBase += str_length("macros/");

	char aTmp[128];
	str_copy(aTmp, pBase, sizeof(aTmp));

	const int ExtLen = str_length(MACRO_EXTENSION);
	const int TmpLen = str_length(aTmp);
	if(TmpLen > ExtLen && str_endswith(aTmp, MACRO_EXTENSION))
		aTmp[TmpLen - ExtLen] = '\0';

	SanitizeName(aTmp, pBuf, BufSize);
}

void CMacros::StartRecording()
{
	BotStop();

	m_Recording = false;
	m_Playing = false;
	m_PlayPos = 0;
	m_SkipChecks = 0;
	m_LastTick = -1;
	m_vFrames.clear();
	m_aLoadedName[0] = '\0';
	m_aSelectedName[0] = '\0';
	m_aMapName[0] = '\0';
	m_aMapSha[0] = '\0';

	const IMap *pMap = GameClient()->Map();
	if(pMap != nullptr && pMap->IsLoaded())
	{
		str_copy(m_aMapName, pMap->BaseName(), sizeof(m_aMapName));
		sha256_str(pMap->Sha256(), m_aMapSha, sizeof(m_aMapSha));
	}

	m_Recording = true;
	SetStatus("Запись...");
	Print("Запись началась. Играй маршрут, потом macro_stop");
}

void CMacros::Stop()
{
	if(m_Recording)
	{
		m_Recording = false;
		m_LastTick = -1;
		char aBuf[160];
		str_format(aBuf, sizeof(aBuf), "Запись остановлена: %d тиков (%.1f с)", FrameCount(), FrameCount() / (float)TICK_SPEED);
		SetStatus(aBuf);
		Print(aBuf);
	}
	else if(m_BotEnabled)
	{
		BotStop();
	}
	else if(m_Playing)
	{
		m_Playing = false;
		m_LastTick = -1;
		SetStatus("Воспроизведение остановлено");
		Print("Воспроизведение остановлено");
	}
}

// Быстрое чтение только заголовка макроса (без кадров) — для списка и проверок
bool CMacros::ReadMacroHeader(const char *pName, char *pDisplay, int DisplaySize) const
{
	if(pName == nullptr || pName[0] == '\0')
		return false;

	char aName[64];
	NormalizeName(pName, aName, sizeof(aName));

	char aPath[IO_MAX_PATH_LENGTH];
	MakePath(aName, aPath, sizeof(aPath));

	IOHANDLE File = Storage()->OpenFile(aPath, IOFLAG_READ, IStorage::TYPE_SAVE);
	if(File == nullptr)
		return false;

	char aMagic[4];
	int Version = 0;
	char aMap[MACRO_MAP_NAME_SIZE] = "";
	char aSha[MACRO_MAP_SHA_SIZE] = "";
	char aDisp[MACRO_DISPLAY_SIZE] = "";
	int TickSpeed = 0;
	int NumFrames = 0;

	bool Ok = io_read(File, aMagic, sizeof(aMagic)) == (unsigned)sizeof(aMagic) &&
		  mem_comp(aMagic, MACRO_MAGIC, 4) == 0 &&
		  io_read(File, &Version, sizeof(Version)) == (unsigned)sizeof(Version) &&
		  (Version == MACRO_FORMAT_VERSION || Version == MACRO_FORMAT_VERSION_LEGACY) &&
		  io_read(File, aMap, sizeof(aMap)) == (unsigned)sizeof(aMap) &&
		  io_read(File, aSha, sizeof(aSha)) == (unsigned)sizeof(aSha);

	if(Ok && Version >= 3)
		Ok = io_read(File, aDisp, sizeof(aDisp)) == (unsigned)sizeof(aDisp);

	if(Ok)
		Ok = io_read(File, &TickSpeed, sizeof(TickSpeed)) == (unsigned)sizeof(TickSpeed) &&
		     io_read(File, &NumFrames, sizeof(NumFrames)) == (unsigned)sizeof(NumFrames);

	io_close(File);

	if(!Ok || NumFrames <= 0 || NumFrames > MAX_FRAMES)
		return false;

	if(pDisplay != nullptr && DisplaySize > 0)
		str_copy(pDisplay, aDisp[0] != '\0' ? aDisp : aName, DisplaySize);
	return true;
}

bool CMacros::LoadFileFrames(const char *pName, char *pMapName, int MapNameSize, char *pMapSha, int MapShaSize, char *pDisplay, int DisplaySize, std::vector<SFrame> &vFrames) const
{
	if(pName == nullptr || pName[0] == '\0')
		return false;

	char aName[64];
	NormalizeName(pName, aName, sizeof(aName));

	char aPath[IO_MAX_PATH_LENGTH];
	MakePath(aName, aPath, sizeof(aPath));

	IOHANDLE File = Storage()->OpenFile(aPath, IOFLAG_READ, IStorage::TYPE_SAVE);
	if(File == nullptr)
		return false;

	char aMagic[4];
	int Version = 0;
	char aMap[MACRO_MAP_NAME_SIZE] = "";
	char aSha[MACRO_MAP_SHA_SIZE] = "";
	char aDisp[MACRO_DISPLAY_SIZE] = "";
	int TickSpeed = 0;
	int NumFrames = 0;

	bool Ok = io_read(File, aMagic, sizeof(aMagic)) == (unsigned)sizeof(aMagic) &&
		  mem_comp(aMagic, MACRO_MAGIC, 4) == 0 &&
		  io_read(File, &Version, sizeof(Version)) == (unsigned)sizeof(Version) &&
		  (Version == MACRO_FORMAT_VERSION || Version == MACRO_FORMAT_VERSION_LEGACY) &&
		  io_read(File, aMap, sizeof(aMap)) == (unsigned)sizeof(aMap) &&
		  io_read(File, aSha, sizeof(aSha)) == (unsigned)sizeof(aSha);

	// версия 3 хранит отображаемое имя (UTF-8) прямо в файле
	if(Ok && Version >= 3)
		Ok = io_read(File, aDisp, sizeof(aDisp)) == (unsigned)sizeof(aDisp);

	if(Ok)
		Ok = io_read(File, &TickSpeed, sizeof(TickSpeed)) == (unsigned)sizeof(TickSpeed) &&
		     io_read(File, &NumFrames, sizeof(NumFrames)) == (unsigned)sizeof(NumFrames);

	if(!Ok || NumFrames <= 0 || NumFrames > MAX_FRAMES)
	{
		io_close(File);
		return false;
	}

	vFrames.clear();
	vFrames.reserve((size_t)NumFrames);
	for(int i = 0; i < NumFrames; i++)
	{
		SFrame Frame;
		if(io_read(File, &Frame.m_Input, sizeof(Frame.m_Input)) != (unsigned)sizeof(Frame.m_Input) ||
			io_read(File, &Frame.m_Pos, sizeof(Frame.m_Pos)) != (unsigned)sizeof(Frame.m_Pos))
		{
			io_close(File);
			vFrames.clear();
			return false;
		}
		vFrames.push_back(Frame);
	}
	io_close(File);

	if(pMapName != nullptr && MapNameSize > 0)
		str_copy(pMapName, aMap, MapNameSize);
	if(pMapSha != nullptr && MapShaSize > 0)
		str_copy(pMapSha, aSha, MapShaSize);
	if(pDisplay != nullptr && DisplaySize > 0)
	{
		if(Version >= 3 && aDisp[0] != '\0')
			str_copy(pDisplay, aDisp, DisplaySize);
		else
			str_copy(pDisplay, aName, DisplaySize);
	}
	return true;
}

void CMacros::CleanDisplayName(const char *pName, char *pBuf, int BufSize)
{
	if(pName == nullptr)
	{
		pBuf[0] = '\0';
		return;
	}

	const char *pBase = pName;
	if(str_startswith(pBase, "macros/"))
		pBase += str_length("macros/");

	char aTmp[128];
	str_copy(aTmp, pBase, sizeof(aTmp));

	const int ExtLen = str_length(MACRO_EXTENSION);
	int TmpLen = str_length(aTmp);
	if(TmpLen > ExtLen && str_endswith(aTmp, MACRO_EXTENSION))
	{
		aTmp[TmpLen - ExtLen] = '\0';
		TmpLen -= ExtLen;
	}

	const char *pStart = aTmp;
	while(*pStart == ' ' || *pStart == '\t')
		pStart++;

	str_copy(pBuf, pStart, BufSize);

	int Len = str_length(pBuf);
	while(Len > 0 && (pBuf[Len - 1] == ' ' || pBuf[Len - 1] == '\t'))
		pBuf[--Len] = '\0';

	// не оставляем обрезанный посреди UTF-8 символа хвост
	while(Len > 0 && ((unsigned char)pBuf[Len - 1] & 0xC0) == 0x80)
		pBuf[--Len] = '\0';
}

void CMacros::Save(const char *pName)
{
	if(m_vFrames.empty())
	{
		Print("Нечего сохранять: макрос пуст");
		SetStatus("Нечего сохранять");
		return;
	}

	char aDisplay[MACRO_DISPLAY_SIZE];
	if(pName != nullptr && pName[0] != '\0')
	{
		CleanDisplayName(pName, aDisplay, sizeof(aDisplay));
		if(aDisplay[0] == '\0')
			str_copy(aDisplay, "macro", sizeof(aDisplay));
	}
	else
	{
		char aTimestamp[32];
		str_timestamp(aTimestamp, sizeof(aTimestamp));
		str_format(aDisplay, sizeof(aDisplay), "%s %s", m_aMapName[0] != '\0' ? m_aMapName : "map", aTimestamp);
	}

	Storage()->CreateFolder(MACRO_FOLDER, IStorage::TYPE_SAVE);

	// ASCII-имя файла; НИКОГДА не затираем существующий макрос —
	// при совпадении имени добавляем номер: «маршрут», «маршрут_2», «маршрут_3» …
	char aName[64];
	SanitizeName(aDisplay, aName, sizeof(aName));
	{
		char aBase[48];
		str_copy(aBase, aName, sizeof(aBase));
		char aPath[IO_MAX_PATH_LENGTH];
		MakePath(aName, aPath, sizeof(aPath));
		int Counter = 1;
		while(Storage()->FileExists(aPath, IStorage::TYPE_SAVE) && Counter < 1000)
		{
			Counter++;
			str_format(aName, sizeof(aName), "%.40s_%d", aBase, Counter);
			MakePath(aName, aPath, sizeof(aPath));
		}
		if(Counter > 1)
		{
			char aDisp2[MACRO_DISPLAY_SIZE];
			str_format(aDisp2, sizeof(aDisp2), "%s %d", aDisplay, Counter);
			str_copy(aDisplay, aDisp2, sizeof(aDisplay));
		}
	}

	char aPath[IO_MAX_PATH_LENGTH];
	MakePath(aName, aPath, sizeof(aPath));

	IOHANDLE File = Storage()->OpenFile(aPath, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(File == nullptr)
	{
		Print("Не удалось открыть файл для записи");
		SetStatus("Ошибка сохранения");
		return;
	}

	io_write(File, MACRO_MAGIC, 4);
	int Version = MACRO_FORMAT_VERSION;
	io_write(File, &Version, sizeof(Version));
	io_write(File, m_aMapName, MACRO_MAP_NAME_SIZE);
	io_write(File, m_aMapSha, MACRO_MAP_SHA_SIZE);
	char aDispWrite[MACRO_DISPLAY_SIZE] = "";
	str_copy(aDispWrite, aDisplay, sizeof(aDispWrite));
	io_write(File, aDispWrite, MACRO_DISPLAY_SIZE);
	int TickSpeed = TICK_SPEED;
	io_write(File, &TickSpeed, sizeof(TickSpeed));
	int NumFrames = FrameCount();
	io_write(File, &NumFrames, sizeof(NumFrames));

	for(const SFrame &Frame : m_vFrames)
	{
		io_write(File, &Frame.m_Input, sizeof(Frame.m_Input));
		io_write(File, &Frame.m_Pos, sizeof(Frame.m_Pos));
	}

	io_close(File);

	str_copy(m_aLoadedName, aName, sizeof(m_aLoadedName));
	str_copy(m_aLoadedDisplay, aDisplay, sizeof(m_aLoadedDisplay));
	str_copy(m_aSelectedName, aName, sizeof(m_aSelectedName));
	m_BufferDirty = false;

	char aBuf[240];
	str_format(aBuf, sizeof(aBuf), "Сохранено: «%s» (%d тиков) → %s", aDisplay, NumFrames, aPath);
	SetStatus(aBuf);
	Print(aBuf);
}

bool CMacros::Load(const char *pName)
{
	if(pName == nullptr || pName[0] == '\0')
	{
		Print("Укажи имя макроса: macro_load <имя>");
		return false;
	}

	char aFile[64];
	if(!FindMacroFile(pName, aFile, sizeof(aFile)))
	{
		char aBuf[200];
		str_format(aBuf, sizeof(aBuf), "Макрос не найден: %s", pName);
		Print(aBuf);
		SetStatus("Макрос не найден");
		return false;
	}

	char aMap[MACRO_MAP_NAME_SIZE] = "";
	char aSha[MACRO_MAP_SHA_SIZE] = "";
	char aDisp[MACRO_DISPLAY_SIZE] = "";
	std::vector<SFrame> vFrames;
	if(!LoadFileFrames(aFile, aMap, sizeof(aMap), aSha, sizeof(aSha), aDisp, sizeof(aDisp), vFrames))
	{
		char aPath[IO_MAX_PATH_LENGTH];
		MakePath(aFile, aPath, sizeof(aPath));
		char aBuf[200];
		str_format(aBuf, sizeof(aBuf), "Файл макроса повреждён: %s", aPath);
		Print(aBuf);
		SetStatus("Ошибка загрузки");
		return false;
	}

	BotStop();

	m_vFrames = std::move(vFrames);
	m_Recording = false;
	m_Playing = false;
	m_PlayPos = 0;
	m_SkipChecks = 0;
	m_BufferDirty = false;
	str_copy(m_aLoadedName, aFile, sizeof(m_aLoadedName));
	str_copy(m_aLoadedDisplay, aDisp[0] != '\0' ? aDisp : aFile, sizeof(m_aLoadedDisplay));
	str_copy(m_aSelectedName, aFile, sizeof(m_aSelectedName));
	str_copy(m_aMapName, aMap, sizeof(m_aMapName));
	str_copy(m_aMapSha, aSha, sizeof(m_aMapSha));

	const IMap *pMap = GameClient()->Map();
	if(pMap != nullptr && pMap->IsLoaded() && m_aMapSha[0] != '\0')
	{
		char aCurSha[MACRO_MAP_SHA_SIZE];
		sha256_str(pMap->Sha256(), aCurSha, sizeof(aCurSha));
		if(str_comp(aCurSha, m_aMapSha) != 0)
		{
			char aBuf[220];
			str_format(aBuf, sizeof(aBuf), "Внимание: макрос записан на другой версии карты (%s)", m_aMapName);
			Print(aBuf);
		}
	}

	char aBuf[240];
	str_format(aBuf, sizeof(aBuf), "Загружен макрос «%s»: %d тиков (%.1f с)", m_aLoadedDisplay, FrameCount(), FrameCount() / (float)TICK_SPEED);
	SetStatus(aBuf);
	Print(aBuf);
	return true;
}

void CMacros::Play()
{
	if(m_vFrames.empty())
	{
		Print("Сначала запиши или загрузи макрос");
		SetStatus("Макрос не загружен");
		return;
	}

	m_Recording = false;
	m_Playing = true;
	m_PlayPos = 0;
	m_SkipChecks = 10;
	m_LastTick = -1;
	SetStatus("Воспроизведение...");
	Print("Воспроизведение началось");
}

void CMacros::SyncToNearest()
{
	if(m_vFrames.empty())
	{
		Print("Сначала запиши или загрузи макрос");
		return;
	}

	int Index = 0;
	float Dist = 0.0f;
	if(!FindNearestFrame(GameClient()->m_LocalCharacterPos, Index, Dist))
	{
		Print("В макросе нет кадров");
		return;
	}

	if(Dist > (float)m_Tolerance * 4.0f)
	{
		char aBuf[160];
		str_format(aBuf, sizeof(aBuf), "Слишком далеко от маршрута: %d юнитов", round_to_int(Dist));
		SetStatus(aBuf);
		Print(aBuf);
		return;
	}

	m_Recording = false;
	m_Playing = true;
	m_PlayPos = Index;
	m_SkipChecks = 10;
	m_LastTick = -1;

	char aBuf[160];
	str_format(aBuf, sizeof(aBuf), "Синк: кадр %d, дистанция %d", Index, round_to_int(Dist));
	SetStatus(aBuf);
	Print(aBuf);
}

bool CMacros::FindNearestFrame(vec2 Pos, int &OutIndex, float &OutDist) const
{
	return FindNearestFrameIn(m_vFrames, Pos, OutIndex, OutDist);
}

bool CMacros::FindNearestFrameIn(const std::vector<SFrame> &vFrames, vec2 Pos, int &OutIndex, float &OutDist)
{
	if(vFrames.empty())
		return false;

	float BestDist = 1.0e30f;
	int BestIndex = 0;
	for(int i = 0; i < (int)vFrames.size(); i++)
	{
		const float Dist = length(vFrames[i].m_Pos - Pos);
		if(Dist < BestDist)
		{
			BestDist = Dist;
			BestIndex = i;
		}
	}

	OutIndex = BestIndex;
	OutDist = BestDist;
	return true;
}

void CMacros::Delete(const char *pName)
{
	if(pName == nullptr || pName[0] == '\0')
	{
		Print("Укажи имя макроса: macro_delete <имя>");
		return;
	}

	char aFile[64];
	if(!FindMacroFile(pName, aFile, sizeof(aFile)))
	{
		char aBuf[200];
		str_format(aBuf, sizeof(aBuf), "Макрос не найден: %s", pName);
		Print(aBuf);
		return;
	}

	char aPath[IO_MAX_PATH_LENGTH];
	MakePath(aFile, aPath, sizeof(aPath));

	if(!Storage()->RemoveFile(aPath, IStorage::TYPE_SAVE))
	{
		char aBuf[200];
		str_format(aBuf, sizeof(aBuf), "Не удалось удалить: %s", aPath);
		Print(aBuf);
		return;
	}

	if(str_comp(m_aLoadedName, aFile) == 0)
	{
		m_aLoadedName[0] = '\0';
		m_aLoadedDisplay[0] = '\0';
		m_Playing = false;
		m_Recording = false;
		m_PlayPos = 0;
		m_vFrames.clear();
	}

	char aBuf[200];
	str_format(aBuf, sizeof(aBuf), "Удалён макрос: %s", aFile);
	SetStatus(aBuf);
	Print(aBuf);
}

std::vector<CMacros::SMacroEntry> CMacros::ListMacroEntries() const
{
	// ВАЖНО: Storage()->FindFiles ищет ТОЧНОЕ имя (маски не поддерживает),
	// поэтому список файлов получаем через ListDirectory
	std::vector<std::string> vFiles;
	Storage()->ListDirectory(IStorage::TYPE_SAVE, MACRO_FOLDER, [](const char *pName, int IsDir, int DirType, void *pUser) -> int {
		if(IsDir)
			return 0;
		const int Len = str_length(pName);
		const int ExtLen = str_length(MACRO_EXTENSION);
		if(Len > ExtLen && !str_comp_nocase(pName + Len - ExtLen, MACRO_EXTENSION))
			static_cast<std::vector<std::string> *>(pUser)->emplace_back(pName);
		return 0;
	}, &vFiles);

	std::sort(vFiles.begin(), vFiles.end());

	std::vector<SMacroEntry> vEntries;
	vEntries.reserve(vFiles.size());
	const size_t ExtLen = str_length(MACRO_EXTENSION);
	for(const std::string &File : vFiles)
	{
		SMacroEntry Entry;
		Entry.m_File = File;
		if(Entry.m_File.size() > ExtLen && Entry.m_File.compare(Entry.m_File.size() - ExtLen, ExtLen, MACRO_EXTENSION) == 0)
			Entry.m_File.resize(Entry.m_File.size() - ExtLen);

		// читаем ТОЛЬКО заголовок — без загрузки всех кадров (быстро)
		char aDisp[MACRO_DISPLAY_SIZE] = "";
		if(ReadMacroHeader(Entry.m_File.c_str(), aDisp, sizeof(aDisp)) && aDisp[0] != '\0')
			Entry.m_Display = aDisp;
		else
			Entry.m_Display = Entry.m_File;
		vEntries.push_back(std::move(Entry));
	}
	return vEntries;
}

std::vector<std::string> CMacros::ListMacros() const
{
	std::vector<std::string> vNames;
	for(const SMacroEntry &Entry : ListMacroEntries())
		vNames.push_back(Entry.m_Display);
	return vNames;
}

bool CMacros::FindMacroFile(const char *pName, char *pOutFile, int OutSize) const
{
	if(pName == nullptr || pName[0] == '\0')
		return false;

	// 1) имя файла (ASCII) напрямую
	char aName[64];
	NormalizeName(pName, aName, sizeof(aName));
	char aPath[IO_MAX_PATH_LENGTH];
	MakePath(aName, aPath, sizeof(aPath));
	if(Storage()->FileExists(aPath, IStorage::TYPE_SAVE))
	{
		str_copy(pOutFile, aName, OutSize);
		return true;
	}

	// 2) по отображаемому имени (UTF-8, хранится в файле)
	for(const SMacroEntry &Entry : ListMacroEntries())
	{
		if(str_comp(Entry.m_Display.c_str(), pName) == 0 || str_comp(Entry.m_File.c_str(), pName) == 0)
		{
			str_copy(pOutFile, Entry.m_File.c_str(), OutSize);
			return true;
		}
	}
	return false;
}

void CMacros::PrintList() const
{
	const std::vector<SMacroEntry> vEntries = ListMacroEntries();
	if(vEntries.empty())
	{
		Print("Макросов нет");
		return;
	}

	char aBuf[220];
	str_format(aBuf, sizeof(aBuf), "Макросов: %d", (int)vEntries.size());
	Print(aBuf);
	for(const SMacroEntry &Entry : vEntries)
	{
		str_format(aBuf, sizeof(aBuf), "  %s  [%s]", Entry.m_Display.c_str(), Entry.m_File.c_str());
		Print(aBuf);
	}
}

void CMacros::OnLocalInput(int *pData, int &Size)
{
	const bool BotActive = m_BotEnabled && m_BotState != BOT_OFF;
	if(!m_Recording && !m_Playing && !BotActive)
		return;

	// Один кадр макроса = один игровой тик, а не один вызов отправки ввода:
	// CControls::SnapInput возвращает 0, когда ввод не менялся, и такие тики
	// иначе выпадали бы из записи (хук/прыжок/поворот теряли длительность).
	const int Tick = Client()->PredGameTick(g_Config.m_ClDummy);
	if(Tick == m_LastTick)
		return;

	const int Delta = m_LastTick >= 0 ? Tick - m_LastTick : 1;
	m_LastTick = Tick;

	if(m_Recording)
		RecordFrame(Delta);
	else if(m_Playing)
		PlayFrame(pData, Size, Delta);
	else if(BotActive)
		BotTick(pData, Size, Delta);
}

void CMacros::RecordFrame(int Delta)
{
	if((int)m_vFrames.size() >= MAX_FRAMES)
	{
		m_Recording = false;
		SetStatus("Буфер записи переполнен");
		Print("Запись остановлена: достигнут лимит 10 минут");
		return;
	}

	// пропущенные тики (например, при просадке FPS) заполняем предыдущим вводом,
	// чтобы длительность маршрута не съезжала
	if(!m_vFrames.empty() && Delta > 1)
	{
		const SFrame Prev = m_vFrames.back();
		for(int i = 1; i < Delta && (int)m_vFrames.size() < MAX_FRAMES; i++)
			m_vFrames.push_back(Prev);
	}

	if((int)m_vFrames.size() >= MAX_FRAMES)
		return;

	SFrame Frame;
	Frame.m_Input = GameClient()->m_Controls.m_aInputData[MACRO_PLAYER];
	Frame.m_Pos = TeePos();
	m_vFrames.push_back(Frame);
	m_BufferDirty = true;
}

void CMacros::PlayFrame(int *pData, int &Size, int Delta)
{
	if(m_vFrames.empty())
	{
		m_Playing = false;
		return;
	}

	if(Delta > 1)
		m_PlayPos += Delta - 1;

	if(m_PlayPos < 0)
		m_PlayPos = 0;

	if(m_PlayPos >= (int)m_vFrames.size())
	{
		if(m_BotEnabled && m_BotState == BOT_PLAYING)
		{
			BotOnPlaybackEnded();
			return;
		}
		if(m_Loop)
		{
			m_PlayPos = 0;
		}
		else
		{
			m_Playing = false;
			SetStatus("Воспроизведение закончено");
			Print("Воспроизведение закончено");
			return;
		}
	}

	const vec2 CurPos = TeePos();

	// бот: если воспроизведение не продвигается по маршруту (например, путь
	// перекрыт игроком) — считаем маршрут заблокированным и переключаемся
	if(m_BotEnabled && m_BotState == BOT_PLAYING)
	{
		if(m_PlayPos > m_BotProgressPos)
		{
			m_BotProgressPos = m_PlayPos;
			m_BotProgressTicks = 0;
		}
		else
		{
			m_BotProgressTicks++;
			if(m_BotProgressTicks > BOT_PLAYING_STALL_TICKS)
			{
				BotFailPath("маршрут заблокирован (нет прогресса)");
				return;
			}
		}
	}

	// Во время воспроизведения макроса тишка может штатно проходить через фриз.
	// Пока она заморожена и находится НА маршруте — просто играем кадры.
	// Если её сбили в фриз (позиция не совпадает с маршрутом) или она висит
	// дольше обычной заморозки — делаем ресет.
	const bool FrozenPlayback = m_BotEnabled && m_BotState == BOT_PLAYING && BotTeeFrozen();
	if(FrozenPlayback)
	{
		m_BotFrozenTicks++;
		const float FrozenDist = length(CurPos - m_vFrames[m_PlayPos].m_Pos);
		if(FrozenDist > (float)m_BotResetDist)
			m_BotFrozenOffRouteTicks++;
		else
			m_BotFrozenOffRouteTicks = 0;

		// 1 c в заморозке не на своём месте ИЛИ 5 c в заморозке вообще
		if(m_BotFrozenOffRouteTicks > TICK_SPEED || m_BotFrozenTicks > TICK_SPEED * 5)
		{
			BotDoReset("сбит во фриз");
			return;
		}
	}
	else
	{
		m_BotFrozenTicks = 0;
		m_BotFrozenOffRouteTicks = 0;
	}

	// расчистка пути: раз в ~0.2 с проверяем, не стоит ли кто-то на маршруте впереди
	if(m_BotEnabled && m_BotState == BOT_PLAYING && m_BotAutoReset && !FrozenPlayback)
	{
		if(--m_BotClearCheckTicks <= 0)
		{
			m_BotClearCheckTicks = 10;
			BotTryClearing();
			if(m_BotState == BOT_CLEARING)
				return;
		}
	}

	if(FrozenPlayback)
	{
		// проверки не выполняем
	}
	else if(m_SkipChecks > 0)
	{
		m_SkipChecks--;
	}
	else
	{
		const float Dist = length(CurPos - m_vFrames[m_PlayPos].m_Pos);
		if(Dist > (float)m_Tolerance)
		{
			// бот с авторесетом: сбит/подвинули — ресет и повтор маршрута с начала
			if(m_BotEnabled && m_BotState == BOT_PLAYING && m_BotAutoReset && Dist > (float)m_BotResetDist)
			{
				BotDoReset("сбит с маршрута");
				return;
			}

			int NewIndex = 0;
			float NewDist = 0.0f;
			bool FoundSync = false;
			{
				// ищем кадр только рядом (±BOT_AUTOSYNC_WINDOW), а не по всему маршруту
				const int From = std::max(0, m_PlayPos - BOT_AUTOSYNC_WINDOW);
				const int To = std::min((int)m_vFrames.size() - 1, m_PlayPos + BOT_AUTOSYNC_WINDOW);
				float BestWindowDist = 1.0e30f;
				for(int i = From; i <= To; i++)
				{
					const float D = length(CurPos - m_vFrames[i].m_Pos);
					if(D < BestWindowDist)
					{
						BestWindowDist = D;
						NewIndex = i;
						FoundSync = true;
					}
				}
				if(FoundSync)
					NewDist = BestWindowDist;
			}
			if(m_AutoSync && FoundSync && NewDist <= (float)m_Tolerance)
			{
				m_PlayPos = NewIndex;
				m_SkipChecks = 5;
				char aBuf[160];
				str_format(aBuf, sizeof(aBuf), "Синк на кадр %d (было расхождение %d)", NewIndex, round_to_int(Dist));
				Print(aBuf);
			}
			else if(m_BotEnabled && m_BotState == BOT_PLAYING)
			{
				if(m_BotAutoReset)
				{
					// сбит с маршрута — ресет и повтор пути с начала
					BotDoReset("сбит с маршрута");
					return;
				}
				// бот: сбит с маршрута — умный возврат (A*) вместо остановки
				BotEnterRecovery(m_PlayPos);
				return;
			}
			else
			{
				m_Playing = false;
				char aBuf[200];
				str_format(aBuf, sizeof(aBuf), "Стоп: сход с маршрута на кадре %d, расхождение %d юнитов (порог %d)",
					m_PlayPos, round_to_int(Dist), m_Tolerance);
				SetStatus(aBuf);
				Print(aBuf);
				return;
			}
		}
		else
		{
			// Точная подгонка темпа (микро-дрейф): если в окне ±30 кадров есть кадр,
			// к которому мы заметно ближе, — перескакиваем на него. Это не даёт
			// накапливаться ошибке и в конце маршрута не уезжать от финальной точки.
			int FineIdx = -1;
			float FineDist = Dist;
			const int From = std::max(0, m_PlayPos - 30);
			const int To = std::min((int)m_vFrames.size() - 1, m_PlayPos + 30);
			for(int i = From; i <= To; i++)
			{
				if(i == m_PlayPos)
					continue;
				const float D = length(CurPos - m_vFrames[i].m_Pos);
				if(D < FineDist - 12.0f)
				{
					FineDist = D;
					FineIdx = i;
				}
			}
			if(FineIdx >= 0 && absolute(FineIdx - m_PlayPos) >= 2)
			{
				m_PlayPos = FineIdx;
				m_SkipChecks = 2;
			}
		}
	}

	if(m_PlayPos < 0 || m_PlayPos >= (int)m_vFrames.size())
	{
		m_Playing = false;
		return;
	}

	const SFrame &Frame = m_vFrames[m_PlayPos];

	CNetObj_PlayerInput Input = Frame.m_Input;

	// Прицел хранится как мировая точка (записанная позиция + записанный вектор),
	// поэтому при небольшом расхождении по позиции хук всё равно летит туда же.
	const vec2 AimPos = Frame.m_Pos + vec2((float)Frame.m_Input.m_TargetX, (float)Frame.m_Input.m_TargetY);
	vec2 RelAim = AimPos - CurPos;
	if(RelAim.x == 0.0f && RelAim.y == 0.0f)
		RelAim.x = 1.0f;

	Input.m_TargetX = round_to_int(RelAim.x);
	Input.m_TargetY = round_to_int(RelAim.y);
	if(Input.m_TargetX == 0 && Input.m_TargetY == 0)
		Input.m_TargetX = 1;

	// всегда играем, независимо от того, открыто ли меню/чат во время воспроизведения
	Input.m_PlayerFlags = (int)(((unsigned)Input.m_PlayerFlags & ~(PLAYERFLAG_INPUT_ABSOLUTE | PLAYERFLAG_INPUT_MANUAL)) | PLAYERFLAG_PLAYING);

	mem_copy(pData, &Input, sizeof(Input));
	Size = sizeof(Input);

	// синхронизируем клиентское состояние: прицел, предсказание и рендер курсора
	GameClient()->m_Controls.m_aInputData[MACRO_PLAYER] = Input;
	GameClient()->m_Controls.m_aMousePos[MACRO_PLAYER] = RelAim;
	GameClient()->m_Controls.m_aTargetPos[MACRO_PLAYER] = AimPos;

	m_PlayPos++;
}

// ═══════════════════════════════════════════════════════════════════════════════
// ── Бот маршрутов ──────────────────────────────────────────────────────────────
// ═══════════════════════════════════════════════════════════════════════════════

vec2 CMacros::BotLocalPos() const
{
	return TeePos();
}

// Позиция «основы» (слот 0), даже если игрок переключился на дамми
vec2 CMacros::TeePos() const
{
	if(g_Config.m_ClDummy == MACRO_PLAYER)
		return GameClient()->m_LocalCharacterPos;

	const int MainId = GameClient()->m_aLocalIds[MACRO_PLAYER];
	if(MainId >= 0)
	{
		const vec2 P = GameClient()->m_aClients[MainId].m_Predicted.m_Pos;
		if(P != vec2(0.0f, 0.0f))
			return P;
		return GameClient()->m_aClients[MainId].m_RenderPos;
	}
	return GameClient()->m_LocalCharacterPos;
}

// Заморожена ли «основа» (во фризе) — основание для ресета
bool CMacros::BotTeeFrozen() const
{
	const int MainId = GameClient()->m_aLocalIds[MACRO_PLAYER];
	if(MainId < 0)
		return false;
	if(GameClient()->m_aClients[MainId].m_LiveFrozen || GameClient()->m_aClients[MainId].m_FreezeEnd != 0 || GameClient()->m_aClients[MainId].m_Predicted.m_FreezeEnd != 0)
		return true;
	if(GameClient()->m_Snap.m_aCharacters[MainId].m_HasExtendedData &&
		GameClient()->m_Snap.m_aCharacters[MainId].m_ExtendedData.m_FreezeEnd != 0)
		return true;
	return false;
}

vec2 CMacros::BotLocalVel() const
{
	vec2 Vel = GameClient()->m_PredictedChar.m_Vel;
	if(Vel == vec2(0.0f, 0.0f) && GameClient()->m_Snap.m_pLocalCharacter)
	{
		Vel = vec2(GameClient()->m_Snap.m_pLocalCharacter->m_VelX / 256.0f,
			GameClient()->m_Snap.m_pLocalCharacter->m_VelY / 256.0f);
	}
	return Vel;
}

bool CMacros::BotOnGround() const
{
	return Collision()->IsOnGround(BotLocalPos(), 14.0f);
}

// Построение кеша сетки коллизий (один раз на карту) — ускоряет поиск пути
void CMacros::BotEnsureGrid()
{
	CCollision *pCol = Collision();
	if(pCol == nullptr)
		return;

	const int W = pCol->GetWidth();
	const int H = pCol->GetHeight();
	if(W <= 0 || H <= 0)
		return;

	char aSha[MACRO_MAP_SHA_SIZE] = "";
	const IMap *pMap = GameClient()->Map();
	if(pMap != nullptr && pMap->IsLoaded())
		sha256_str(pMap->Sha256(), aSha, sizeof(aSha));

	if(m_BotGridW == W && m_BotGridH == H && (int)m_aBotCellFlags.size() == W * H &&
		(aSha[0] == '\0' || str_comp(m_aBotGridSha, aSha) == 0))
		return;

	m_BotGridW = W;
	m_BotGridH = H;
	str_copy(m_aBotGridSha, aSha, sizeof(m_aBotGridSha));
	m_aBotCellFlags.assign((size_t)W * H, 0);

	for(int Ty = 0; Ty < H; Ty++)
	{
		for(int Tx = 0; Tx < W; Tx++)
		{
			const float X = Tx * 32.0f + 16.0f;
			const float Y = Ty * 32.0f + 16.0f;
			const int Tile = pCol->GetCollisionAt(X, Y);
			unsigned char Flags = 0;
			if(Tile == TILE_SOLID || Tile == TILE_NOHOOK)
				Flags |= 1;
			else if(Tile == TILE_FREEZE)
				Flags |= 4; // фриз непроходим для поиска пути
			if(Tile == TILE_DEATH || pCol->GetFrontCollisionAt(X, Y) == TILE_DEATH)
				Flags |= 2;
			m_aBotCellFlags[(size_t)Ty * W + Tx] = Flags;
		}
	}
}

bool CMacros::BotCellSolid(int Tx, int Ty) const
{
	// быстрый путь: из кеша сетки
	if(m_BotGridW > 0 && m_BotGridH > 0 && Tx >= 0 && Tx < m_BotGridW && Ty >= 0 && Ty < m_BotGridH)
	{
		const size_t Index = (size_t)Ty * m_BotGridW + Tx;
		if(Index < m_aBotCellFlags.size())
			return (m_aBotCellFlags[Index] & (1 | 4)) != 0;
	}

	const int Width = Collision()->GetWidth();
	const int Height = Collision()->GetHeight();
	if(Tx < 0 || Tx >= Width || Ty < 0 || Ty >= Height)
		return true;
	const float X = Tx * 32.0f + 16.0f;
	const float Y = Ty * 32.0f + 16.0f;
	const int Tile = Collision()->GetCollisionAt(X, Y);
	// фриз тоже считаем непроходимым: бот не должен сам заходить во фриз
	return Tile == TILE_SOLID || Tile == TILE_NOHOOK || Tile == TILE_FREEZE;
}

bool CMacros::BotCellDeath(int Tx, int Ty) const
{
	if(m_BotGridW > 0 && m_BotGridH > 0 && Tx >= 0 && Tx < m_BotGridW && Ty >= 0 && Ty < m_BotGridH)
	{
		const size_t Index = (size_t)Ty * m_BotGridW + Tx;
		if(Index < m_aBotCellFlags.size())
			return (m_aBotCellFlags[Index] & 2) != 0;
	}

	const int Width = Collision()->GetWidth();
	const int Height = Collision()->GetHeight();
	if(Tx < 0 || Tx >= Width || Ty < 0 || Ty >= Height)
		return true;
	const float X = Tx * 32.0f + 16.0f;
	const float Y = Ty * 32.0f + 16.0f;
	return Collision()->GetCollisionAt(X, Y) == TILE_DEATH ||
	       Collision()->GetFrontCollisionAt(X, Y) == TILE_DEATH;
}

void CMacros::BotClearSearch()
{
	m_pBotSearch.reset();
	m_BotWayIndex = 0;
}

void CMacros::BotStop()
{
	m_BotEnabled = false;
	m_BotState = BOT_OFF;
	m_Playing = false;
	m_Recording = false;
	m_BotPathIndex = -1;
	m_aBotPathName[0] = '\0';
	m_BotStateTicks = 0;
	m_BotReplans = 0;
	m_BotWaitingRespawn = false;
	m_BotFarmPickOffset = 0;
	m_BotPathBlockedTries = 0;
	m_BotFrozenTicks = 0;
	m_BotFrozenOffRouteTicks = 0;
	m_BotClearTicks = 0;
	m_BotClearBlocker = -1;
	m_BotClearCheckTicks = 0;
	BotClearSearch();
	SetStatus("Бот выключен");
	Print("Бот выключен");
}

void CMacros::BotToggle()
{
	if(m_BotEnabled)
	{
		BotStop();
		return;
	}

	if(!m_BotHasDest)
	{
		// 1) загруженный макрос — точка = его конец
		if(!m_vFrames.empty())
		{
			m_BotDest = m_vFrames.back().m_Pos;
			m_BotHasDest = true;
			char aBuf[220];
			str_format(aBuf, sizeof(aBuf), "Бот: точка = конец макроса «%s» (%.0f, %.0f)",
				m_aLoadedDisplay[0] != '\0' ? m_aLoadedDisplay : m_aLoadedName, m_BotDest.x, m_BotDest.y);
			Print(aBuf);
		}
		else
		{
			// 2) иначе — берём любой сохранённый макрос с текущей карты
			bool Found = false;
			for(const SMacroEntry &Entry : ListMacroEntries())
			{
				// проверяем только заголовок (без чтения кадров)
				char aDisp[MACRO_DISPLAY_SIZE] = "";
				if(!ReadMacroHeader(Entry.m_File.c_str(), aDisp, sizeof(aDisp)))
					continue;
				// версия карты не важна — карты часто отличаются парой блоков
				if(Load(Entry.m_File.c_str()) && !m_vFrames.empty())
				{
					m_BotDest = m_vFrames.back().m_Pos;
					m_BotHasDest = true;
					Found = true;
					char aBuf[220];
					str_format(aBuf, sizeof(aBuf), "Бот: взял точку из конца макроса «%s» (%.0f, %.0f)",
						m_aLoadedDisplay, m_BotDest.x, m_BotDest.y);
					Print(aBuf);
					break;
				}
			}

			if(!Found)
			{
				Print("Бот: нет ни загруженного, ни сохранённого макроса на этой карте. Запиши/сохрани макрос или укажи точку: macro_bot <x> <y>");
				SetStatus("Бот: нет точки");
				return;
			}
		}
	}

	BotStart(m_BotDest);
}

void CMacros::BotSetDest(vec2 Dest, bool Enable)
{
	m_BotDest = Dest;
	m_BotHasDest = true;

	char aBuf[160];
	str_format(aBuf, sizeof(aBuf), "Точка бота: (%.0f, %.0f)", Dest.x, Dest.y);
	Print(aBuf);

	if(Enable)
		BotStart(Dest);
	else
		SetStatus(aBuf);
}

void CMacros::BotSetArriveRadius(int Radius)
{
	m_BotArriveRadius = std::clamp(Radius, 16, 2048);
	char aBuf[96];
	str_format(aBuf, sizeof(aBuf), "Радиус прибытия: %d юнитов", m_BotArriveRadius);
	SetStatus(aBuf);
	Print(aBuf);
}

void CMacros::BotSetLoop(bool Loop)
{
	m_BotLoop = Loop;
	SetStatus(m_BotLoop ? "Бот: маршруты по кругу" : "Бот: один заход");
}

bool CMacros::GetLoadedEnd(vec2 &Out) const
{
	if(m_vFrames.empty())
		return false;
	Out = m_vFrames.back().m_Pos;
	return true;
}

void CMacros::BotPrintPaths() const
{
	if(m_vBotPaths.empty())
	{
		Print("Бот: маршрутов нет");
		return;
	}
	for(size_t i = 0; i < m_vBotPaths.size(); i++)
	{
		char aBuf[220];
		str_format(aBuf, sizeof(aBuf), "  [%d] %s — %d тиков%s",
			(int)i, m_vBotPaths[i].m_Name.c_str(), (int)m_vBotPaths[i].m_vFrames.size(),
			m_vBotPaths[i].m_Blocked ? " (заблокирован)" : "");
		Print(aBuf);
	}
}

void CMacros::BotStart(vec2 Dest)
{
	m_BotEnabled = true;
	m_BotDest = Dest;
	m_BotHasDest = true;
	m_Recording = false;
	m_BotReplans = 0;
	m_BotStateTicks = 0;
	m_BotWaitingRespawn = false;
	m_BotFarmPickOffset = 0;
	m_BotPathBlockedTries = 0;
	m_BotFrozenTicks = 0;
	m_BotFrozenOffRouteTicks = 0;
	m_BotClearTicks = 0;
	m_BotClearBlocker = -1;
	m_BotClearCheckTicks = 0;
	BotClearSearch();

	char aBuf[160];
	str_format(aBuf, sizeof(aBuf), "Бот включён: точка (%.0f, %.0f)", m_BotDest.x, m_BotDest.y);
	Print(aBuf);

	BotBuildLibrary();
	BotPickPath();
}

void CMacros::BotBuildLibrary()
{
	m_vBotPaths.clear();
	m_vBotOrder.clear();
	m_BotOrderPos = 0;
	m_BotPathIndex = -1;
	m_aBotPathName[0] = '\0';
	m_BotFarmsBusy = false;

	const IMap *pMap = GameClient()->Map();
	if(pMap == nullptr || !pMap->IsLoaded())
	{
		Print("Бот: карта не загружена");
		return;
	}

	char aCurSha[MACRO_MAP_SHA_SIZE];
	sha256_str(pMap->Sha256(), aCurSha, sizeof(aCurSha));

	// ── 1) библиотека маршрутов (кеш: файлы читаем только при изменениях) ──
	const std::vector<SMacroEntry> vEntries = ListMacroEntries();
	const int FileCount = (int)vEntries.size();
	const bool CacheValid = !m_vBotLibraryCache.empty() && str_comp(m_aBotLibrarySha, aCurSha) == 0 && m_BotLibraryCount == FileCount;

	int MapMismatch = 0;
	if(!CacheValid)
	{
		m_vBotLibraryCache.clear();
		for(const SMacroEntry &Entry : vEntries)
		{
			char aSha[MACRO_MAP_SHA_SIZE] = "";
			char aDisp[MACRO_DISPLAY_SIZE] = "";
			std::vector<SFrame> vFrames;
			if(!LoadFileFrames(Entry.m_File.c_str(), nullptr, 0, aSha, sizeof(aSha), aDisp, sizeof(aDisp), vFrames))
				continue;
			if(vFrames.empty())
				continue;
			SBotPath Path;
			Path.m_Name = aDisp[0] != '\0' ? aDisp : Entry.m_Display;
			Path.m_vFrames = std::move(vFrames);
			// карты часто отличаются парой блоков — такие маршруты не отбрасываем
			Path.m_ShaMatch = aSha[0] == '\0' || str_comp(aSha, aCurSha) == 0;
			if(!Path.m_ShaMatch)
				MapMismatch++;
			m_vBotLibraryCache.push_back(std::move(Path));
		}

		// если есть маршруты с точной версией карты — используем только их
		int ShaMatches = 0;
		for(const SBotPath &Path : m_vBotLibraryCache)
		{
			if(Path.m_ShaMatch)
				ShaMatches++;
		}
		if(ShaMatches > 0)
			m_vBotLibraryCache.erase(std::remove_if(m_vBotLibraryCache.begin(), m_vBotLibraryCache.end(), [](const SBotPath &Path) { return !Path.m_ShaMatch; }), m_vBotLibraryCache.end());
		else if(!m_vBotLibraryCache.empty())
			Print("Бот: макросы записаны на другой версии карты — использую всё равно");

		str_copy(m_aBotLibrarySha, aCurSha, sizeof(m_aBotLibrarySha));
		m_BotLibraryCount = FileCount;
	}

	// все маршруты: кеш + текущий записанный макрос
	std::vector<const SBotPath *> vAll;
	vAll.reserve(m_vBotLibraryCache.size() + 1);
	for(const SBotPath &Path : m_vBotLibraryCache)
		vAll.push_back(&Path);

	SBotPath Current;
	if(!m_vFrames.empty() && m_aMapSha[0] != '\0' && str_comp(m_aMapSha, aCurSha) == 0)
	{
		Current.m_Name = m_aLoadedDisplay[0] != '\0' ? m_aLoadedDisplay : "(текущий)";
		Current.m_vFrames = m_vFrames;
		Current.m_ShaMatch = true;
		vAll.push_back(&Current);
	}

	if(vAll.empty())
		return; // BotPickPath сообщит, что нет маршрутов

	// ── 2) свободные фармы (концы маршрутов) по возрастанию дистанции ─────
	FarmZonesLoad();

	std::vector<vec2> vFarms;
	for(const SBotPath *pPath : vAll)
	{
		const vec2 End = pPath->m_vFrames.back().m_Pos;
		bool Existing = false;
		for(const vec2 &Farm : vFarms)
		{
			if(distance(Farm, End) <= 200.0f)
			{
				Existing = true;
				break;
			}
		}
		if(!Existing)
			vFarms.push_back(End);
	}

	// занятость: если точка попадает в размеченную зону — проверяем зону,
	// иначе радиус вокруг конца маршрута
	auto FarmOccupied = [&](vec2 Pos) {
		const int Zone = FarmZoneAt(Pos);
		if(Zone >= 0)
			return FarmZoneOccupied(Zone);
		return PointOccupied(Pos, 96.0f);
	};

	const vec2 Pos = BotLocalPos();
	std::vector<std::pair<float, vec2>> vFree;
	for(const vec2 &Farm : vFarms)
	{
		if(FarmOccupied(Farm))
			continue;
		vFree.push_back({distance(Pos, Farm), Farm});
	}

	if(vFree.empty())
	{
		m_BotFarmsBusy = true;
		m_BotFreeFarmCount = 0;
		m_BotState = BOT_WAITING;
		m_BotStateTicks = 0;
		m_BotRetryTime = time_get() + (int64_t)time_freq() * 3;
		SetStatus("Бот: все фармы заняты — стою на месте");
		Print("Бот: все фармы заняты (к которым есть макросы) — стою на месте и жду");
		return;
	}

	std::sort(vFree.begin(), vFree.end(), [](const std::pair<float, vec2> &A, const std::pair<float, vec2> &B) { return A.first < B.first; });

	m_BotFreeFarmCount = (int)vFree.size();
	m_BotFarmPickOffset = std::clamp(m_BotFarmPickOffset, 0, m_BotFreeFarmCount - 1);
	m_BotDest = vFree[m_BotFarmPickOffset].second;
	m_BotHasDest = true;

	char aBuf[240];
	str_format(aBuf, sizeof(aBuf), "Бот: фарм #%d из %d свободных — цель (%.0f, %.0f)",
		m_BotFarmPickOffset + 1, m_BotFreeFarmCount, m_BotDest.x, m_BotDest.y);
	Print(aBuf);
	SetStatus(aBuf);

	// ── 3) маршруты к выбранному фарму ────────────────────────────────────
	SBotPath Closest;
	float ClosestDist = 1.0e30f;
	for(const SBotPath *pPath : vAll)
	{
		const float DestDist = distance(pPath->m_vFrames.back().m_Pos, m_BotDest);
		if(DestDist > (float)BOT_DEST_MATCH)
		{
			if(DestDist < ClosestDist)
			{
				ClosestDist = DestDist;
				Closest.m_Name = pPath->m_Name + " (ближайший)";
				Closest.m_vFrames = pPath->m_vFrames;
			}
			continue;
		}
		m_vBotPaths.push_back(*pPath);
	}

	if(m_vBotPaths.empty() && !Closest.m_vFrames.empty())
	{
		m_vBotPaths.push_back(std::move(Closest));
		Print("Бот: к выбранному фарму нет маршрута — беру ближайший по концу");
	}

	// ── 4) перемешиваем порядок маршрутов ────────────────────────────────
	m_vBotOrder.resize(m_vBotPaths.size());
	for(int i = 0; i < (int)m_vBotOrder.size(); i++)
		m_vBotOrder[i] = i;
	for(int i = (int)m_vBotOrder.size() - 1; i > 0; i--)
	{
		int j = round_to_int(random_float() * (i + 1));
		j = std::clamp(j, 0, i);
		std::swap(m_vBotOrder[i], m_vBotOrder[j]);
	}

	str_format(aBuf, sizeof(aBuf), "Бот: маршрутов: %d, к выбранному фарму: %d (с другой версией карты: %d)", (int)vAll.size(), (int)m_vBotPaths.size(), MapMismatch);
	Print(aBuf);
}

bool CMacros::BotPickPath()
{
	if(m_vBotPaths.empty())
	{
		m_Playing = false;
		m_BotState = BOT_WAITING;
		m_BotStateTicks = 0;
		m_BotRetryTime = time_get() + (int64_t)time_freq() * 3;
		if(m_BotFarmsBusy)
		{
			SetStatus("Бот: все фармы заняты — стою на месте");
			Print("Бот: все фармы заняты — жду, пока освободится");
		}
		else
		{
			SetStatus("Бот: нет макросов-маршрутов под эту карту — жду");
			Print("Бот: нет макросов-маршрутов под текущую карту — жду (запиши/сохрани маршруты на этой карте)");
		}
		return true;
	}

	const int64_t Now = time_get();

	// собираем все подходящие маршруты (доступные для входа)
	struct SCandidate
	{
		int m_PathIdx;
		int m_FrameIdx;
		float m_Dist;
	};
	std::vector<SCandidate> vClear; // путь свободен
	std::vector<SCandidate> vBlocked; // по пути кто-то стоит
	float BestClearDist = 1.0e30f;
	float BestBlockedDist = 1.0e30f;

	for(int n = 0; n < (int)m_vBotOrder.size(); n++)
	{
		const int PathIdx = m_vBotOrder[(m_BotOrderPos + n) % (int)m_vBotOrder.size()];
		SBotPath &Path = m_vBotPaths[PathIdx];

		if(Path.m_Blocked)
		{
			if(Now < Path.m_BlockedUntil)
				continue; // ещё заблокирован — пробуем следующий
			Path.m_Blocked = false;
		}

		// вход на маршрут: ближайший кадр к текущей позиции
		int Idx = 0;
		float Dist = 0.0f;
		if(!FindNearestFrameIn(Path.m_vFrames, BotLocalPos(), Idx, Dist))
			continue;
		if(Dist > (float)BOT_JOIN_TOLERANCE)
			continue; // этот маршрут начинается далеко отсюда

		if(PathBlocked(Path.m_vFrames, BOT_PATH_BLOCK_RADIUS))
		{
			vBlocked.push_back({PathIdx, Idx, Dist});
			BestBlockedDist = std::min(BestBlockedDist, Dist);
		}
		else
		{
			vClear.push_back({PathIdx, Idx, Dist});
			BestClearDist = std::min(BestClearDist, Dist);
		}
	}

	// если свободных путей нет, а есть занятые — пробуем другую фарму,
	// перебрав все — идём по занятому пути
	std::vector<SCandidate> *pList = nullptr;
	float BestDistForList = 0.0f;
	if(!vClear.empty())
	{
		pList = &vClear;
		BestDistForList = BestClearDist;
		m_BotPathBlockedTries = 0;
	}
	else if(!vBlocked.empty())
	{
		m_BotPathBlockedTries++;
		if(m_BotFreeFarmCount > 0 && m_BotPathBlockedTries <= m_BotFreeFarmCount)
		{
			m_BotFarmPickOffset = (m_BotFarmPickOffset + 1) % m_BotFreeFarmCount;
			m_Playing = false;
			m_BotState = BOT_WAITING;
			m_BotStateTicks = 0;
			m_BotRetryTime = time_get() + (int64_t)time_freq() / 2;
			SetStatus("Бот: путь к фарму занят игроком — пробую другую фарму");
			Print("Бот: путь к фарму занят игроком — пробую другую фарму");
			return true;
		}
		pList = &vBlocked;
		BestDistForList = BestBlockedDist;
	}

	int BestPath = -1;
	int BestIdx = 0;
	float BestDist = 0.0f;
	if(pList != nullptr && !pList->empty())
	{
		// среди близких по удобству входа маршрутов выбираем СЛУЧАЙНЫЙ
		std::vector<const SCandidate *> vGood;
		for(const SCandidate &Cand : *pList)
		{
			if(Cand.m_Dist <= BestDistForList * 1.5f + 64.0f)
				vGood.push_back(&Cand);
		}
		const int PickIdx = vGood.size() <= 1 ? 0 : std::clamp(round_to_int(random_float() * (vGood.size() - 1)), 0, (int)vGood.size() - 1);
		BestPath = vGood[PickIdx]->m_PathIdx;
		BestIdx = vGood[PickIdx]->m_FrameIdx;
		BestDist = vGood[PickIdx]->m_Dist;
	}

	if(BestPath >= 0)
	{
		SBotPath &Path = m_vBotPaths[BestPath];
		m_BotPathIndex = BestPath;
		str_copy(m_aBotPathName, Path.m_Name.c_str(), sizeof(m_aBotPathName));
		m_vFrames = Path.m_vFrames; // активный маршрут
		m_Recording = false;
		m_SkipChecks = 10;
		m_LastTick = -1;
		m_BotStateTicks = 0;

		char aBuf[220];
		str_format(aBuf, sizeof(aBuf), "Бот выбрал маршрут «%s» (%d тиков, до входа %d юн.)", m_aBotPathName, (int)m_vFrames.size(), round_to_int(BestDist));
		Print(aBuf);

		if(BestDist <= (float)m_Tolerance)
		{
			m_BotState = BOT_PLAYING;
			m_Playing = true;
			m_PlayPos = std::clamp(BestIdx + 1, 0, (int)m_vFrames.size());
			m_BotProgressPos = m_PlayPos;
			m_BotProgressTicks = 0;
			SetStatus("Бот: играю маршрут");
		}
		else if(m_BotAutoReset)
		{
			// ждём, пока бот окажется на маршруте (после респауна не бежим вслепую)
			m_Playing = false;
			m_BotState = BOT_WAITING;
			m_BotStateTicks = 0;
			m_BotRetryTime = Now + (int64_t)time_freq() * 2;
			char aStatus[220];
			str_format(aStatus, sizeof(aStatus), "Бот: жду маршрут под текущую позицию (ближайший в %d юн.)", round_to_int(BestDist));
			SetStatus(aStatus);
			Print(aStatus);
		}
		else
		{
			m_Playing = false;
			m_BotState = BOT_RECOVERING;
			m_BotRecoverTries = 0;
			m_BotRecoverIndex = std::clamp(BestIdx + BOT_LOOKAHEAD, 0, (int)m_vFrames.size() - 1);
			BotStartSearch(BotLocalPos(), m_vFrames[m_BotRecoverIndex].m_Pos, m_BotRecoverIndex);
			char aStatus[220];
			str_format(aStatus, sizeof(aStatus), "Бот: вход на маршрут, кадр %d", m_BotRecoverIndex);
			SetStatus(aStatus);
		}
		return true;
	}

	// рядом с текущей позицией маршрутов нет — ждём (не идём вслепую)
	m_Playing = false;
	m_BotState = BOT_WAITING;
	m_BotStateTicks = 0;
	m_BotRetryTime = Now + (int64_t)time_freq() * 2;
	SetStatus("Бот: жду маршрут под текущую позицию…");
	Print("Бот: маршрутов рядом с текущей позицией нет — жду");
	return true;
}

void CMacros::BotDoReset(const char *pReason)
{
	const int64_t Now = time_get();
	// анти-спам: не чаще раза в 1.5 секунды
	if(Now - m_BotLastResetTime < (int64_t)time_freq() * 3 / 2)
		return;
	m_BotLastResetTime = Now;

	m_Playing = false;
	BotClearSearch();
	m_BotState = BOT_WAITING;
	m_BotStateTicks = 0;
	m_BotWaitingRespawn = true;
	m_BotProgressTicks = 0;
	m_BotFrozenTicks = 0;
	m_BotFrozenOffRouteTicks = 0;

	char aBuf[220];
	str_format(aBuf, sizeof(aBuf), "Бот: %s — ресет, повторю маршрут к точке", pReason);
	SetStatus(aBuf);
	Print(aBuf);

	if(GameClient()->m_Snap.m_pLocalCharacter != nullptr)
		GameClient()->SendKill();
}

void CMacros::BotRestartRoute()
{
	m_BotWaitingRespawn = false;
	BotClearSearch();
	m_Playing = false;
	m_BotFarmPickOffset = 0;
	m_BotPathBlockedTries = 0;

	// после респауна СНАЧАЛА ищем макрос-маршрут (пересобираем библиотеку
	// под текущую карту/точку), а потом уже идём — иначе бот играет кадры
	// от чужой позиции и «сбивает» макрос
	BotBuildLibrary();
	BotPickPath();
}

void CMacros::BotSetAutoReset(bool On)
{
	m_BotAutoReset = On;
	SetStatus(m_BotAutoReset ? "Бот: авторесет включён" : "Бот: авторесет выключен");
	Print(m_BotAutoReset ? "Бот: при сбитии/смерти — ресет и повтор маршрута" : "Бот: при сбитии — возврат A* (без ресета)");
}

void CMacros::BotSetResetDist(int Dist)
{
	m_BotResetDist = std::clamp(Dist, 16, 1024);
	char aBuf[96];
	str_format(aBuf, sizeof(aBuf), "Бот: порог ресета при сбитии: %d юнитов", m_BotResetDist);
	SetStatus(aBuf);
	Print(aBuf);
}

void CMacros::BotEnterRecovery(int FromPlayPos)
{
	if(m_BotPathIndex < 0 || m_vFrames.empty())
	{
		BotFailPath("сбит с маршрута, но активного маршрута нет");
		return;
	}

	m_Playing = false;
	m_BotState = BOT_RECOVERING;
	m_BotStateTicks = 0;
	m_BotRecoverTries = 0;
	m_BotProgressTicks = 0;
	m_BotRecoverIndex = std::clamp(FromPlayPos + BOT_LOOKAHEAD, 0, (int)m_vFrames.size() - 1);
	BotStartSearch(BotLocalPos(), m_vFrames[m_BotRecoverIndex].m_Pos, m_BotRecoverIndex);

	char aBuf[200];
	str_format(aBuf, sizeof(aBuf), "Сбит с маршрута (кадр %d) — возвращаюсь к кадру %d", FromPlayPos, m_BotRecoverIndex);
	SetStatus(aBuf);
	Print(aBuf);
}

void CMacros::BotStartSearch(vec2 From, vec2 To, int RecoverIndex)
{
	BotEnsureGrid();
	BotClearSearch();
	m_pBotSearch = std::make_unique<SBotSearch>();
	SBotSearch *pS = m_pBotSearch.get();
	pS->m_To = To;
	pS->m_RecoverIndex = RecoverIndex;
	pS->m_WayIndex = 0;
	pS->m_HookHold = 0;
	pS->m_ClimbTicks = 0;

	const int Width = Collision()->GetWidth();
	const int Height = Collision()->GetHeight();

	// стартовый тайл — ближайший свободный около текущей позиции
	int Sx = (int)floorf(From.x / 32.0f);
	int Sy = (int)floorf(From.y / 32.0f);
	bool StartOk = false;
	for(int R = 0; R <= 2 && !StartOk; R++)
	{
		for(int Dy = -R; Dy <= R && !StartOk; Dy++)
		{
			for(int Dx = -R; Dx <= R && !StartOk; Dx++)
			{
				const int Tx = Sx + Dx;
				const int Ty = Sy + Dy;
				if(Tx < 0 || Tx >= Width || Ty < 0 || Ty >= Height)
					continue;
				if(!BotCellSolid(Tx, Ty) && !BotCellDeath(Tx, Ty))
				{
					Sx = Tx;
					Sy = Ty;
					StartOk = true;
				}
			}
		}
	}

	// целевой тайл — ближайший свободный около точки
	int Tx = (int)floorf(To.x / 32.0f);
	int Ty = (int)floorf(To.y / 32.0f);
	bool TargetOk = false;
	for(int R = 0; R <= 3 && !TargetOk; R++)
	{
		for(int Dy = -R; Dy <= R && !TargetOk; Dy++)
		{
			for(int Dx = -R; Dx <= R && !TargetOk; Dx++)
			{
				const int Cx = Tx + Dx;
				const int Cy = Ty + Dy;
				if(Cx < 0 || Cx >= Width || Cy < 0 || Cy >= Height)
					continue;
				if(!BotCellSolid(Cx, Cy) && !BotCellDeath(Cx, Cy))
				{
					Tx = Cx;
					Ty = Cy;
					TargetOk = true;
				}
			}
		}
	}

	if(!StartOk || !TargetOk)
	{
		pS->m_Done = true;
		pS->m_Found = false;
		Print("Бот: не нашёл свободного тайла для поиска пути");
		return;
	}

	pS->m_TargetX = Tx;
	pS->m_TargetY = Ty;

	// область поиска: вокруг старта и цели (Дейкстра не растекается по всей карте)
	const int Margin = 40;
	pS->m_MinX = std::max(0, std::min(Sx, Tx) - Margin);
	pS->m_MaxX = std::min(Width - 1, std::max(Sx, Tx) + Margin);
	pS->m_MinY = std::max(0, std::min(Sy, Ty) - Margin);
	pS->m_MaxY = std::min(Height - 1, std::max(Sy, Ty) + Margin);

	SBotSearch::SNode Start;
	Start.m_G = 0;
	Start.m_Parent = -1;
	Start.m_State = 1;
	const int64_t StartKey = BotTileKey(Sx, Sy);
	pS->m_Nodes.emplace(StartKey, Start);
	pS->m_Open.push({0, StartKey});
}

void CMacros::BotStepSearch(int Budget)
{
	if(m_pBotSearch == nullptr || m_pBotSearch->m_Done)
		return;

	SBotSearch *pS = m_pBotSearch.get();
	const int Width = Collision()->GetWidth();
	const int Height = Collision()->GetHeight();

	auto InBounds = [&](int X, int Y) { return X >= 0 && X < Width && Y >= 0 && Y < Height; };

	// Дейкстра: приоритет — только стоимость пути G (без эвристики)
	auto TryRelax = [&](int64_t FromKey, int FromG, int X, int Y, int Cost, unsigned char Kind, int HTx, int HTy)
	{
		if(!InBounds(X, Y))
			return;
		if(X < pS->m_MinX || X > pS->m_MaxX || Y < pS->m_MinY || Y > pS->m_MaxY)
			return;
		if(BotCellSolid(X, Y) || BotCellDeath(X, Y))
			return;
		const int64_t Key = BotTileKey(X, Y);
		const int G = FromG + Cost;
		auto It = pS->m_Nodes.find(Key);
		if(It != pS->m_Nodes.end())
		{
			if(It->second.m_State == 2 || G >= It->second.m_G)
				return;
			It->second.m_G = G;
			It->second.m_Parent = FromKey;
			It->second.m_EdgeKind = Kind;
			It->second.m_HookTx = HTx;
			It->second.m_HookTy = HTy;
			It->second.m_State = 1;
		}
		else
		{
			SBotSearch::SNode Node;
			Node.m_G = G;
			Node.m_Parent = FromKey;
			Node.m_State = 1;
			Node.m_EdgeKind = Kind;
			Node.m_HookTx = HTx;
			Node.m_HookTy = HTy;
			pS->m_Nodes.emplace(Key, Node);
		}
		pS->m_Open.push({G, Key});
	};

	const int64_t TargetKey = BotTileKey(pS->m_TargetX, pS->m_TargetY);

	for(int Step = 0; Step < Budget && !pS->m_Done; Step++)
	{
		if(pS->m_Open.empty())
		{
			pS->m_Done = true;
			pS->m_Found = false;
			break;
		}

		const int64_t Key = pS->m_Open.top().second;
		pS->m_Open.pop();
		auto It = pS->m_Nodes.find(Key);
		if(It == pS->m_Nodes.end() || It->second.m_State == 2)
			continue; // устаревшая запись в куче
		It->second.m_State = 2;

		pS->m_Expanded++;
		if(pS->m_Expanded > 100000)
		{
			pS->m_Done = true;
			pS->m_Found = false;
			break;
		}

		if(Key == TargetKey)
		{
			pS->m_Done = true;
			pS->m_Found = true;
			break;
		}

		const int X = BotKeyTx(Key);
		const int Y = BotKeyTy(Key);
		const int G = It->second.m_G;
		const bool Standing = BotCellSolid(X, Y + 1); // под ногами земля

		// ── WALK (можно и шагнуть с края — дальше FALL) ──
		{
			for(int Dir = -1; Dir <= 1; Dir += 2)
			{
				const int Nx = X + Dir;
				if(!InBounds(Nx, Y))
					continue;
				if(BotCellSolid(Nx, Y) || BotCellDeath(Nx, Y))
					continue;
				TryRelax(Key, G, Nx, Y, 1, 0, 0, 0);
			}
		}

		// ── JUMP ──
		if(Standing)
		{
			for(int Dy = 1; Dy <= 3; Dy++)
			{
				for(int Dx = -4; Dx <= 4; Dx++)
				{
					const int Nx = X + Dx;
					const int Ny = Y - Dy;
					if(!InBounds(Nx, Ny))
						continue;
					if(BotCellSolid(Nx, Ny) || BotCellDeath(Nx, Ny))
						continue;

					// просвет по дуге прыжка (сэмплы прямой старт→финиш)
					const vec2 A = vec2(X * 32.0f + 16.0f, Y * 32.0f + 16.0f);
					const vec2 B = vec2(Nx * 32.0f + 16.0f, Ny * 32.0f + 16.0f);
					bool Clear = true;
					for(int s = 1; s <= 7 && Clear; s++)
					{
						const vec2 P = mix(A, B, s / 8.0f);
						const int Cx = (int)floorf(P.x / 32.0f);
						const int Cy = (int)floorf(P.y / 32.0f);
						if(!InBounds(Cx, Cy))
						{
							Clear = false;
							break;
						}
						if(BotCellSolid(Cx, Cy) || BotCellDeath(Cx, Cy))
							Clear = false;
					}
					if(!Clear)
						continue;
					TryRelax(Key, G, Nx, Ny, 2, 0, 0, 0);
				}
			}
		}

		// ── FALL ──
		{
			const int Ny = Y + 1;
			if(InBounds(X, Ny) && !BotCellSolid(X, Ny) && !BotCellDeath(X, Ny))
				TryRelax(Key, G, X, Ny, 1, 0, 0, 0);
		}

		// ── HOOK (когда цель выше — карабкаемся) ──
		if(Y - pS->m_TargetY >= 2)
		{
			const vec2 From = vec2(X * 32.0f + 16.0f, Y * 32.0f + 16.0f);
			for(int Hy = Y - 1; Hy >= Y - 8 && Hy >= 0; Hy--)
			{
				for(int Hx = X - 6; Hx <= X + 6; Hx++)
				{
					if(!InBounds(Hx, Hy))
						continue;
					if(Collision()->GetCollisionAt(Hx * 32.0f + 16.0f, Hy * 32.0f + 16.0f) != TILE_SOLID)
						continue;

					// луч от центра ноды до тайла-цели должен быть чистым
					const vec2 To = vec2(Hx * 32.0f + 16.0f, Hy * 32.0f + 16.0f);
					bool Clear = true;
					for(int s = 1; s <= 6 && Clear; s++)
					{
						const vec2 P = mix(From, To, s / 7.0f);
						if(Collision()->CheckPoint(P))
							Clear = false;
					}
					if(!Clear)
						continue;

					// приземляемся на тайл сверху или рядом с ним
					for(int Side = -1; Side <= 1; Side++)
					{
						const int Nx = Hx + Side;
						const int Ny = Hy - 1;
						if(!InBounds(Nx, Ny))
							continue;
						if(BotCellSolid(Nx, Ny) || BotCellDeath(Nx, Ny))
							continue;
						TryRelax(Key, G, Nx, Ny, 4, 1, Hx, Hy);
					}
				}
			}
		}
	}

	if(pS->m_Done && pS->m_Found)
	{
		// восстанавливаем путь: родители от цели к старту
		std::vector<std::pair<vec2, unsigned char>> vRev;
		int64_t Key = TargetKey;
		for(int Guard = 0; Guard < 30000; Guard++)
		{
			auto It = pS->m_Nodes.find(Key);
			if(It == pS->m_Nodes.end())
				break;
			if(It->second.m_EdgeKind == 1)
				vRev.emplace_back(vec2(It->second.m_HookTx * 32.0f + 16.0f, It->second.m_HookTy * 32.0f + 16.0f), 1);
			vRev.emplace_back(vec2(BotKeyTx(Key) * 32.0f + 16.0f, BotKeyTy(Key) * 32.0f + 16.0f), 0);
			if(It->second.m_Parent < 0)
				break;
			Key = It->second.m_Parent;
		}

		std::vector<std::pair<vec2, unsigned char>> vRaw;
		vRaw.reserve(vRev.size());
		for(auto It = vRev.rbegin(); It != vRev.rend(); ++It)
			vRaw.push_back(*It);

		// сжатие: убираем средние коллинеарные точки движения
		pS->m_Waypoints.clear();
		pS->m_WayKinds.clear();
		for(size_t i = 0; i < vRaw.size(); i++)
		{
			if(vRaw[i].second == 1)
			{
				pS->m_Waypoints.push_back(vRaw[i].first);
				pS->m_WayKinds.push_back(1);
				continue;
			}

			bool Keep = true;
			if(i > 0 && i + 1 < vRaw.size() && vRaw[i - 1].second == 0 && vRaw[i + 1].second == 0)
			{
				const vec2 D1 = vRaw[i].first - vRaw[i - 1].first;
				const vec2 D2 = vRaw[i + 1].first - vRaw[i].first;
				const bool SameH = (D1.x > 0.0f) == (D2.x > 0.0f) && (D1.x < 0.0f) == (D2.x < 0.0f) && D1.y == 0.0f && D2.y == 0.0f;
				const bool SameV = (D1.y > 0.0f) == (D2.y > 0.0f) && (D1.y < 0.0f) == (D2.y < 0.0f) && D1.x == 0.0f && D2.x == 0.0f;
				if(SameH || SameV)
					Keep = false;
			}
			if(Keep)
			{
				pS->m_Waypoints.push_back(vRaw[i].first);
				pS->m_WayKinds.push_back(0);
			}
		}

		pS->m_WayIndex = 0;
		pS->m_HookHold = 0;
	}
}

void CMacros::BotSearchReached()
{
	const vec2 Pos = BotLocalPos();

	if(m_BotState == BOT_RECOVERING)
	{
		const int Idx = m_BotRecoverIndex;
		if(Idx >= 0 && Idx < (int)m_vFrames.size())
		{
			if(distance(Pos, m_vFrames[Idx].m_Pos) <= std::max((float)m_Tolerance * 2.0f, 64.0f))
			{
				BotResumePlayback(Idx + 1);
				return;
			}
			// чуть не дотянули — перепрокладываем к той же точке
			BotStartSearch(Pos, m_vFrames[Idx].m_Pos, Idx);
			return;
		}
		BotFailPath("точка возврата потеряна");
		return;
	}

	// BOT_NAVIGATING
	if(distance(Pos, m_BotDest) <= (float)m_BotArriveRadius)
	{
		BotClearSearch();
		m_Playing = false;
		m_BotState = BOT_ARRIVED;
		m_BotStateTicks = 0;
		SetStatus("Бот дошёл до точки");
		Print("Бот дошёл до точки назначения");
		return;
	}

	if(++m_BotReplans > BOT_MAX_REPLANS)
	{
		BotFailPath("не удалось дойти до точки");
		return;
	}
	BotStartSearch(Pos, m_BotDest, -1);
}

void CMacros::BotFailPath(const char *pReason)
{
	char aBuf[220];
	str_format(aBuf, sizeof(aBuf), "Бот: %s", pReason);
	Print(aBuf);
	SetStatus(aBuf);
	BotClearSearch();
	m_Playing = false;

	if(m_BotState == BOT_NAVIGATING)
	{
		if(++m_BotReplans > BOT_MAX_REPLANS)
		{
			Print("Бот: не удалось дойти до точки, выключаюсь");
			BotStop();
			return;
		}
		// перепрокладываем путь к точке
		BotStartSearch(BotLocalPos(), m_BotDest, -1);
		return;
	}

	// RECOVERING/PLAYING: блокируем текущий маршрут и пробуем другой
	if(m_BotPathIndex >= 0 && m_BotPathIndex < (int)m_vBotPaths.size())
	{
		SBotPath &Path = m_vBotPaths[m_BotPathIndex];
		Path.m_Blocked = true;
		Path.m_BlockedUntil = time_get() + (int64_t)time_freq() * BOT_BLOCK_TIME_S;
		char aBuf2[200];
		str_format(aBuf2, sizeof(aBuf2), "Маршрут «%s» заблокирован на %d с — переключаюсь", Path.m_Name.c_str(), BOT_BLOCK_TIME_S);
		Print(aBuf2);
	}
	m_BotPathIndex = -1;
	m_aBotPathName[0] = '\0';
	BotPickPath();
}

void CMacros::BotOnPlaybackEnded()
{
	m_Playing = false;

	// финальная доводка: если после маршрута мы не у финальной точки — возвращаемся
	// к последнему кадру через A*, иначе «прибытие» будет далеко от цели
	if(m_BotEnabled && !m_vFrames.empty() &&
		distance(BotLocalPos(), m_vFrames.back().m_Pos) > (float)m_Tolerance * 1.5f)
	{
		m_BotState = BOT_RECOVERING;
		m_BotStateTicks = 0;
		m_BotRecoverTries = 0;
		m_BotRecoverIndex = (int)m_vFrames.size() - 1;
		BotStartSearch(BotLocalPos(), m_vFrames.back().m_Pos, m_BotRecoverIndex);
		Print("Бот: конец маршрута — довожу до финальной точки");
		return;
	}

	BotClearSearch();
	char aBuf[200];
	str_format(aBuf, sizeof(aBuf), "Бот дошёл до точки по маршруту «%s»", m_aBotPathName[0] != '\0' ? m_aBotPathName : "(A*)");
	SetStatus(aBuf);
	Print(aBuf);
	m_BotState = BOT_ARRIVED;
	m_BotStateTicks = 0;
}

void CMacros::BotResumePlayback(int FrameIndex)
{
	BotClearSearch();
	m_Recording = false;
	m_Playing = true;
	m_BotState = BOT_PLAYING;
	m_BotStateTicks = 0;
	m_PlayPos = std::clamp(FrameIndex, 0, (int)m_vFrames.size());
	m_BotProgressPos = m_PlayPos;
	m_BotProgressTicks = 0;
	m_BotFrozenTicks = 0;
	m_BotFrozenOffRouteTicks = 0;
	m_BotClearTicks = 0;
	m_BotClearBlocker = -1;
	m_SkipChecks = 12;
	m_LastTick = -1;

	if(m_PlayPos >= (int)m_vFrames.size())
	{
		BotOnPlaybackEnded();
		return;
	}

	char aBuf[160];
	str_format(aBuf, sizeof(aBuf), "Вернулся на маршрут — кадр %d", m_PlayPos);
	SetStatus(aBuf);
	Print(aBuf);
}

void CMacros::BotTick(int *pData, int &Size, int Delta)
{
	(void)Delta;

	if(!m_BotEnabled)
		return;

	const bool HasChar = GameClient()->m_Snap.m_pLocalCharacter != nullptr && GameClient()->m_Snap.m_LocalClientId >= 0;

	// бот мёртв — ждём респаун, потом продолжим маршрут
	if(!HasChar)
	{
		if(m_BotState == BOT_PLAYING || m_BotState == BOT_RECOVERING || m_BotState == BOT_NAVIGATING || m_BotState == BOT_ARRIVED || m_BotState == BOT_CLEARING)
		{
			if(!m_BotWaitingRespawn)
			{
				m_BotWaitingRespawn = true;
				m_Playing = false;
				m_BotState = BOT_WAITING;
				m_BotStateTicks = 0;
				SetStatus("Бот: убит — жду респаун, потом продолжу маршрут");
				Print("Бот: убит — жду респаун, потом продолжу маршрут");
			}
		}
		return;
	}

	// респаун случился — перезапускаем маршрут с начала
	if(m_BotWaitingRespawn)
	{
		BotRestartRoute();
		return;
	}

	// бот замёрз во фризе — ресет
	if(m_BotAutoReset && (m_BotState == BOT_RECOVERING || m_BotState == BOT_NAVIGATING || m_BotState == BOT_ARRIVED) && BotTeeFrozen())
	{
		BotDoReset("замёрз во фризе");
		return;
	}

	switch(m_BotState)
	{
	case BOT_RECOVERING:
	case BOT_NAVIGATING:
	{
		m_BotStateTicks++;
		if(m_BotStateTicks > BOT_RECOVER_TIMEOUT_TICKS)
		{
			BotFailPath(m_BotState == BOT_RECOVERING ? "таймаут возврата на маршрут" : "таймаут пути к точке");
			break;
		}

		if(m_pBotSearch == nullptr)
		{
			BotFailPath(m_BotState == BOT_RECOVERING ? "потерян поиск возврата" : "потерян поиск пути");
			break;
		}

		if(!m_pBotSearch->m_Done)
			BotStepSearch(4000);

		if(m_pBotSearch->m_Done && !m_pBotSearch->m_Found)
		{
			if(m_BotState == BOT_RECOVERING)
			{
				// вторая попытка: возврат не к кадру впереди, а к ближайшему кадру маршрута
				if(m_BotRecoverTries < 1 && m_BotPathIndex >= 0 && !m_vFrames.empty())
				{
					m_BotRecoverTries++;
					int Idx = 0;
					float Dist = 0.0f;
					if(FindNearestFrameIn(m_vFrames, BotLocalPos(), Idx, Dist))
					{
						m_BotRecoverIndex = Idx;
						BotStartSearch(BotLocalPos(), m_vFrames[Idx].m_Pos, Idx);
						char aBuf[200];
						str_format(aBuf, sizeof(aBuf), "Возврат вперёд не найден — пробую ближайший кадр %d (%d юнитов)", Idx, round_to_int(Dist));
						Print(aBuf);
						break;
					}
				}
				BotFailPath("путь к маршруту не найден");
			}
			else
			{
				BotFailPath("путь к точке не найден");
			}
			break;
		}

		BotDrive(pData, Size);
		break;
	}
	case BOT_CLEARING:
		BotDriveClearing(pData, Size);
		break;
	case BOT_ARRIVED:
		// стоим у точки (фарма): если оттащили/сбили — ресет и снова по маршруту
		if(m_BotAutoReset && distance(TeePos(), m_BotDest) > (float)m_BotArriveRadius * 2.0f)
		{
			BotDoReset("оттащили от точки");
		}
		else if(m_BotLoop)
		{
			BotPickPath();
		}
		break;
	case BOT_WAITING:
		if(time_get() >= m_BotRetryTime)
		{
			// перепроверяем, не освободился ли другой фарм
			BotBuildLibrary();
			BotPickPath();
		}
		break;
	default:
		break;
	}
}

void CMacros::BotDrive(int *pData, int &Size)
{
	const vec2 Pos = BotLocalPos();
	const bool Ground = BotOnGround();

	CNetObj_PlayerInput Input;
	mem_zero(&Input, sizeof(Input));
	Input.m_PlayerFlags = PLAYERFLAG_PLAYING;

	if(m_pBotSearch == nullptr || m_pBotSearch->m_Waypoints.empty())
	{
		mem_copy(pData, &Input, sizeof(Input));
		Size = sizeof(Input);
		return;
	}

	SBotSearch *pS = m_pBotSearch.get();

	if(pS->m_WayIndex >= (int)pS->m_Waypoints.size())
	{
		BotSearchReached();
		mem_copy(pData, &Input, sizeof(Input));
		Size = sizeof(Input);
		return;
	}

	const vec2 Wp = pS->m_Waypoints[pS->m_WayIndex];
	const unsigned char Kind = pS->m_WayKinds[pS->m_WayIndex];

	if(Kind == 1)
	{
		// хук-манёвр: цепляемся за тайл и вытягиваем себя наверх
		const vec2 Dir = Wp - Pos;
		const float Dist = length(Dir);
		if(Dist < 44.0f)
		{
			pS->m_WayIndex++;
			pS->m_HookHold = 0;
			pS->m_ClimbTicks = 30; // фаза залезания: хук + прыжок, чтобы закатиться на тайл
		}
		else
		{
			Input.m_Hook = 1;
			Input.m_TargetX = round_to_int(Dir.x);
			Input.m_TargetY = round_to_int(Dir.y);
			Input.m_Direction = Dir.x > 10.0f ? 1 : (Dir.x < -10.0f ? -1 : 0);
			if(Ground)
				Input.m_Jump = 1; // подпрыгиваем, чтобы закатиться на тайл
			pS->m_HookHold++;
			if(pS->m_HookHold > 90)
			{
				BotFailPath("хук-манёвр не удался");
				mem_copy(pData, &Input, sizeof(Input));
				Size = sizeof(Input);
				return;
			}
		}
	}
	else if(pS->m_ClimbTicks > 0)
	{
		// фаза залезания после хука: держим хук и прыжок, двигаемся к следующей точке
		pS->m_ClimbTicks--;
		pS->m_HookHold = 0;
		const vec2 D = Wp - Pos;
		Input.m_Hook = 1;
		Input.m_Jump = 1;
		Input.m_Direction = D.x > 12.0f ? 1 : (D.x < -12.0f ? -1 : 0);
		Input.m_TargetX = round_to_int(D.x);
		Input.m_TargetY = round_to_int(D.y);
	}
	else
	{
		pS->m_HookHold = 0;

		vec2 D = Wp - Pos;
		if(length(D) < 44.0f)
		{
			pS->m_WayIndex++;
			if(pS->m_WayIndex >= (int)pS->m_Waypoints.size())
			{
				BotSearchReached();
				mem_copy(pData, &Input, sizeof(Input));
				Size = sizeof(Input);
				return;
			}
			D = pS->m_Waypoints[pS->m_WayIndex] - Pos;
		}

		const int Dir = D.x > 12.0f ? 1 : (D.x < -12.0f ? -1 : 0);
		Input.m_Direction = Dir;

		// стена прямо по курсу — прыгаем
		const bool WallAhead = Dir != 0 &&
			(Collision()->CheckPoint(Pos.x + Dir * 22.0f, Pos.y - 6.0f) ||
				Collision()->CheckPoint(Pos.x + Dir * 22.0f, Pos.y - 22.0f));
		// цель выше и близко по горизонтали — прыгаем
		const bool NeedUp = D.y < -30.0f && absolute(D.x) < 96.0f;
		const bool Ceiling = Collision()->CheckPoint(Pos.x, Pos.y - 40.0f);

		if(Ground && (WallAhead || NeedUp) && !Ceiling)
			Input.m_Jump = 1;

		Input.m_TargetX = round_to_int(D.x);
		Input.m_TargetY = round_to_int(D.y);
	}

	mem_copy(pData, &Input, sizeof(Input));
	Size = sizeof(Input);

	// синхронизируем клиентское состояние (прицел и рендер)
	GameClient()->m_Controls.m_aInputData[MACRO_PLAYER] = Input;
	GameClient()->m_Controls.m_aMousePos[MACRO_PLAYER] = vec2((float)Input.m_TargetX, (float)Input.m_TargetY);
	GameClient()->m_Controls.m_aTargetPos[MACRO_PLAYER] = Pos + vec2((float)Input.m_TargetX, (float)Input.m_TargetY);

	// анти-застревание: нет прогресса ~3 секунды — путь считается неудачным
	if(m_BotStuckTicks == 0 || distance(Pos, m_BotStuckPos) > 24.0f)
	{
		m_BotStuckPos = Pos;
		m_BotStuckTicks = 0;
	}
	else
	{
		m_BotStuckTicks++;
		if(m_BotStuckTicks > 150)
		{
			BotFailPath(m_BotState == BOT_RECOVERING ? "застрял при возврате" : "застрял по пути к точке");
		}
	}
}

// ═══════════════════════════════════════════════════════════════════════════════
// ── Фарм-зоны (разметка на карте, проверка занятости, выбор цели) ──────────────
// ═══════════════════════════════════════════════════════════════════════════════

const CMacros::SFarmZone *CMacros::FarmZone(int Index) const
{
	if(Index < 0 || Index >= (int)m_vFarmZones.size())
		return nullptr;
	return &m_vFarmZones[Index];
}

void CMacros::FarmZonesAdd(vec2 A, vec2 B)
{
	SFarmZone Z;
	Z.m_Min = vec2(std::min(A.x, B.x), std::min(A.y, B.y));
	Z.m_Max = vec2(std::max(A.x, B.x), std::max(A.y, B.y));
	if(Z.m_Max.x - Z.m_Min.x < 16.0f || Z.m_Max.y - Z.m_Min.y < 16.0f)
		return; // слишком маленькая зона

	m_vFarmZones.push_back(Z);
	char aBuf[160];
	str_format(aBuf, sizeof(aBuf), "Фарм #%d добавлен: (%.0f, %.0f)-(%.0f, %.0f)", (int)m_vFarmZones.size(), Z.m_Min.x, Z.m_Min.y, Z.m_Max.x, Z.m_Max.y);
	SetStatus(aBuf);
	Print(aBuf);
	FarmZonesSave();
}

void CMacros::FarmZonesRemoveAt(int Index)
{
	if(Index < 0 || Index >= (int)m_vFarmZones.size())
		return;
	m_vFarmZones.erase(m_vFarmZones.begin() + Index);
	char aBuf[96];
	str_format(aBuf, sizeof(aBuf), "Фарм #%d удалён", Index + 1);
	SetStatus(aBuf);
	Print(aBuf);
	FarmZonesSave();
}

void CMacros::FarmZonesClear()
{
	m_vFarmZones.clear();
	m_ChosenFarm = -1;
	FarmZonesSave();
	SetStatus("Фарм-зоны очищены");
	Print("Фарм-зоны очищены");
}

int CMacros::FarmZoneAt(vec2 WorldPos) const
{
	for(int i = 0; i < (int)m_vFarmZones.size(); i++)
	{
		if(m_vFarmZones[i].Contains(WorldPos))
			return i;
	}
	return -1;
}

bool CMacros::FarmZoneOccupied(int Index) const
{
	if(Index < 0 || Index >= (int)m_vFarmZones.size())
		return false;
	const SFarmZone &Z = m_vFarmZones[Index];
	// не считаем только собственную ОСНОВУ (её ведёт бот);
	// свой дамми и любые другие игроки — считаются занявшими фарм
	const int MainId = GameClient()->m_aLocalIds[MACRO_PLAYER];
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == MainId)
			continue;
		if(!GameClient()->m_Snap.m_aCharacters[i].m_Active)
			continue;
		if(Z.Contains(GameClient()->m_aClients[i].m_RenderPos))
			return true;
	}
	// «болванчики» тоже занимают фарм
	for(const SFakeTee &Tee : m_vFakeTees)
	{
		if(Z.Contains(Tee.m_Pos))
			return true;
	}
	return false;
}

bool CMacros::PointOccupied(vec2 Pos, float Radius) const
{
	const int MainId = GameClient()->m_aLocalIds[MACRO_PLAYER];
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == MainId)
			continue; // свою основу не считаем
		if(!GameClient()->m_Snap.m_aCharacters[i].m_Active)
			continue;
		if(distance(GameClient()->m_aClients[i].m_RenderPos, Pos) <= Radius)
			return true;
	}
	// «болванчики» тоже занимают точку
	for(const SFakeTee &Tee : m_vFakeTees)
	{
		if(distance(Tee.m_Pos, Pos) <= Radius)
			return true;
	}
	return false;
}

// ── «Болванчики»: стоящие фейковые тишки (для проверки фармов) ───────────────

const CMacros::SFakeTee *CMacros::FakeTee(int Index) const
{
	if(Index < 0 || Index >= (int)m_vFakeTees.size())
		return nullptr;
	return &m_vFakeTees[Index];
}

void CMacros::FakeTeeAdd(vec2 Pos)
{
	SFakeTee Tee;
	Tee.m_Pos = Pos;
	m_vFakeTees.push_back(Tee);
	char aBuf[128];
	str_format(aBuf, sizeof(aBuf), "Болванчик #%d заспавнен в (%.0f, %.0f)", (int)m_vFakeTees.size(), Pos.x, Pos.y);
	Print(aBuf);
	SetStatus(aBuf);
}

void CMacros::FakeTeeClear()
{
	m_vFakeTees.clear();
	Print("Все болванчики убраны");
	SetStatus("Болванчики убраны");
}

void CMacros::ConFakeTee(IConsole::IResult *pResult, void *pUser)
{
	CMacros *pThis = (CMacros *)pUser;
	if(pResult->NumArguments() < 2)
	{
		pThis->Print("Использование: fake_tee <x> <y>");
		return;
	}
	pThis->FakeTeeAdd(vec2(pResult->GetFloat(0), pResult->GetFloat(1)));
}

void CMacros::ConFakeTeeHere(IConsole::IResult *pResult, void *pUser)
{
	CMacros *pThis = (CMacros *)pUser;
	pThis->FakeTeeAdd(pThis->TeePos());
}

void CMacros::ConFakeTeeClear(IConsole::IResult *pResult, void *pUser)
{
	((CMacros *)pUser)->FakeTeeClear();
}

// ── Расчистка пути: если на маршруте впереди стоит игрок — скинуть его вниз ─────

void CMacros::BotTryClearing()
{
	if(!m_BotEnabled || m_BotState != BOT_PLAYING || !m_Playing || m_vFrames.empty())
		return;

	const vec2 Pos = TeePos();
	const int MainId = GameClient()->m_aLocalIds[MACRO_PLAYER];

	int Blocker = -1;
	float BestDist = 1.0e30f;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == MainId)
			continue;
		if(!GameClient()->m_Snap.m_aCharacters[i].m_Active)
			continue;
		const vec2 P = GameClient()->m_aClients[i].m_RenderPos;
		if(distance(P, Pos) > 96.0f)
			continue; // не рядом с ботом

		// стоит ли он на участке маршрута впереди (следующие ~0.8 c)
		const int To = std::min((int)m_vFrames.size() - 1, m_PlayPos + 40);
		bool OnPath = false;
		for(int f = m_PlayPos; f <= To; f += 4)
		{
			if(distance(P, m_vFrames[f].m_Pos) <= 48.0f)
			{
				OnPath = true;
				break;
			}
		}
		if(!OnPath)
			continue;

		const float D = distance(P, Pos);
		if(D < BestDist)
		{
			BestDist = D;
			Blocker = i;
		}
	}

	if(Blocker < 0)
		return;

	m_BotClearBlocker = Blocker;
	m_BotClearTicks = 0;
	m_BotState = BOT_CLEARING;
	m_Playing = false;
	BotClearSearch();

	char aBuf[200];
	str_format(aBuf, sizeof(aBuf), "Бот: на маршруте стоит игрок (cid %d) — скидываю его", Blocker);
	Print(aBuf);
	SetStatus(aBuf);
}

void CMacros::BotDriveClearing(int *pData, int &Size)
{
	m_BotClearTicks++;
	const bool GiveUp = m_BotClearTicks > TICK_SPEED * 4; // 4 c хватит
	const int Blocker = m_BotClearBlocker;
	const bool BlockerGone = Blocker < 0 || !GameClient()->m_Snap.m_aCharacters[Blocker].m_Active;

	if(GiveUp || BlockerGone)
	{
		m_BotClearBlocker = -1;
		m_BotClearTicks = 0;
		int Idx = 0;
		float Dist = 0.0f;
		if(!m_vFrames.empty() && FindNearestFrameIn(m_vFrames, TeePos(), Idx, Dist))
		{
			m_BotState = BOT_PLAYING;
			m_Playing = true;
			m_PlayPos = std::clamp(Idx + 1, 0, (int)m_vFrames.size());
			m_SkipChecks = 15;
			m_LastTick = -1;
			m_BotProgressPos = m_PlayPos;
			m_BotProgressTicks = 0;
			SetStatus(BlockerGone ? "Бот: путь свободен — продолжаю маршрут" : "Бот: расчистка не удалась — продолжаю маршрут");
		}
		else
		{
			m_BotState = BOT_WAITING;
			m_BotRetryTime = time_get() + (int64_t)time_freq();
		}
		return;
	}

	const vec2 Pos = TeePos();
	const vec2 BlockerPos = GameClient()->m_aClients[m_BotClearBlocker].m_RenderPos;
	const vec2 Diff = BlockerPos - Pos;
	const float Dist = length(Diff);

	// «понимание карты»: ищем рядом со стоящим игроком яму — столбец без пола,
	// куда его можно скинуть (глубина падения не меньше 4 тайлов)
	const int Bx = (int)floorf(BlockerPos.x / 32.0f);
	const int By = (int)floorf(BlockerPos.y / 32.0f);
	int PushDir = 0; // +1 — яма справа, -1 — слева
	float BestScore = -1.0f;
	for(int dx = -8; dx <= 8; dx++)
	{
		if(dx == 0)
			continue;
		const int Tx = Bx + dx;
		// сразу под ногами пусто (край платформы)?
		if(BotCellSolid(Tx, By + 1) || BotCellSolid(Tx, By + 2))
			continue;
		int Depth = 0;
		for(int dy = 3; dy < 24; dy++)
		{
			if(BotCellSolid(Tx, By + dy))
				break;
			Depth++;
		}
		if(Depth < 4)
			continue;
		const float Score = Depth * 10.0f - std::abs(dx) * 1.5f;
		if(Score > BestScore)
		{
			BestScore = Score;
			PushDir = dx > 0 ? 1 : -1;
		}
	}

	const vec2 Pos2 = Pos;
	if(PushDir == 0)
		PushDir = Pos.x > BlockerPos.x ? 1 : -1; // ямы нет — толкаем от себя

	// проверка, что в точке стоит твёрдый пол
	auto GroundAt = [&](float X, float Y) {
		const int Tx = (int)floorf(X / 32.0f);
		const int Ty = (int)floorf(Y / 32.0f);
		return BotCellSolid(Tx, Ty + 1) || BotCellSolid(Tx, Ty + 2);
	};

	// встаём с ПРОТИВОПОЛОЖНОЙ от ямы стороны, чтобы удар толкал в яму
	float StandX = BlockerPos.x - PushDir * 38.0f;
	if(!GroundAt(StandX, BlockerPos.y))
		StandX = BlockerPos.x - PushDir * 20.0f;
	if(!GroundAt(StandX, BlockerPos.y))
		StandX = Pos2.x;

	const bool RightSide = (Pos2.x - BlockerPos.x) * PushDir < 0.0f;
	const bool SameLevel = std::abs(Pos2.y - BlockerPos.y) < 44.0f;
	const bool InRange = Dist <= 46.0f && RightSide && SameLevel;
	// если за 1 секунду не удалось зайти за спину — бьём по диагонали в сторону ямы
	const bool Desperate = m_BotClearTicks > TICK_SPEED && Dist <= 46.0f && !InRange;

	CNetObj_PlayerInput Input;
	mem_zero(&Input, sizeof(Input));
	Input.m_PlayerFlags = PLAYERFLAG_PLAYING;
	Input.m_WantedWeapon = WEAPON_HAMMER + 1;

	if(InRange)
	{
		// бьём В ИГРОКА (наводимся на него) — отлёт уходит в сторону ямы
		Input.m_TargetX = round_to_int(Diff.x);
		Input.m_TargetY = round_to_int(Diff.y);
		Input.m_Fire = m_BotClearTicks & 1;
	}
	else if(Desperate)
	{
		// наводимся чуть дальше игрока в сторону ямы — толчок пойдёт туда
		const vec2 Aim = (BlockerPos + vec2(PushDir * 26.0f, 0.0f)) - Pos2;
		Input.m_TargetX = round_to_int(Aim.x);
		Input.m_TargetY = round_to_int(Aim.y);
		Input.m_Fire = m_BotClearTicks & 1;
	}
	else
	{
		// заходим на нужную сторону и выравниваемся по высоте
		if(std::abs(Pos2.x - StandX) > 10.0f)
			Input.m_Direction = StandX > Pos2.x ? 1 : -1;
		if(std::abs(Pos2.y - BlockerPos.y) > 22.0f && BotOnGround())
			Input.m_Jump = 1;
		// далеко — подтягиваемся хуком к стоящему (только пока далеко)
		if(Dist > 110.0f)
		{
			Input.m_TargetX = round_to_int(Diff.x);
			Input.m_TargetY = round_to_int(Diff.y);
			Input.m_Hook = ((m_BotClearTicks / 5) & 1) ? 1 : 0;
		}
	}

	mem_copy(pData, &Input, sizeof(Input));
	Size = sizeof(Input);
	const vec2 AimOut = vec2((float)Input.m_TargetX, (float)Input.m_TargetY);
	GameClient()->m_Controls.m_aInputData[MACRO_PLAYER] = Input;
	GameClient()->m_Controls.m_aMousePos[MACRO_PLAYER] = AimOut;
	GameClient()->m_Controls.m_aTargetPos[MACRO_PLAYER] = Pos2 + AimOut;
}

// Проверка: нет ли кого-то на пути маршрута (игрок или болванчик)
bool CMacros::PathBlocked(const std::vector<SFrame> &vFrames, float Radius) const
{
	if(vFrames.empty())
		return false;

	std::vector<vec2> vOthers;
	vOthers.reserve(MAX_CLIENTS);
	const int MainId = GameClient()->m_aLocalIds[MACRO_PLAYER];
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == MainId)
			continue; // свою основу не считаем
		if(!GameClient()->m_Snap.m_aCharacters[i].m_Active)
			continue;
		vOthers.push_back(GameClient()->m_aClients[i].m_RenderPos);
	}
	for(const SFakeTee &Tee : m_vFakeTees)
		vOthers.push_back(Tee.m_Pos);

	if(vOthers.empty())
		return false;

	// прореживаем маршрут до ~120 точек, чтобы проверка была быстрой
	const int Step = std::max(1, (int)vFrames.size() / 120);
	for(int i = 0; i < (int)vFrames.size(); i += Step)
	{
		const vec2 P = vFrames[i].m_Pos;
		for(const vec2 &Other : vOthers)
		{
			if(distance(P, Other) <= Radius)
				return true;
		}
	}
	// последняя точка (финиш)
	if(distance(vFrames.back().m_Pos, vFrames.front().m_Pos) > 1.0f)
	{
		for(const vec2 &Other : vOthers)
		{
			if(distance(vFrames.back().m_Pos, Other) <= Radius)
				return true;
		}
	}
	return false;
}

void CMacros::FarmZonesSave() const
{
	const IMap *pMap = GameClient()->Map();
	if(pMap == nullptr || !pMap->IsLoaded())
		return;

	char aSha[MACRO_MAP_SHA_SIZE];
	sha256_str(pMap->Sha256(), aSha, sizeof(aSha));

	Storage()->CreateFolder(MACRO_FOLDER, IStorage::TYPE_SAVE);

	char aPath[IO_MAX_PATH_LENGTH];
	str_format(aPath, sizeof(aPath), "%s/farms_%.16s.txt", MACRO_FOLDER, aSha);

	IOHANDLE File = Storage()->OpenFile(aPath, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(File == nullptr)
		return;

	for(const SFarmZone &Z : m_vFarmZones)
	{
		char aLine[128];
		str_format(aLine, sizeof(aLine), "%.1f %.1f %.1f %.1f\n", Z.m_Min.x, Z.m_Min.y, Z.m_Max.x, Z.m_Max.y);
		io_write(File, aLine, str_length(aLine));
	}
	io_close(File);
}

void CMacros::FarmZonesLoad()
{
	m_vFarmZones.clear();

	const IMap *pMap = GameClient()->Map();
	if(pMap == nullptr || !pMap->IsLoaded())
		return;

	char aSha[MACRO_MAP_SHA_SIZE];
	sha256_str(pMap->Sha256(), aSha, sizeof(aSha));
	str_copy(m_aFarmSha, aSha, sizeof(m_aFarmSha));

	char aPath[IO_MAX_PATH_LENGTH];
	str_format(aPath, sizeof(aPath), "%s/farms_%.16s.txt", MACRO_FOLDER, aSha);

	IOHANDLE File = Storage()->OpenFile(aPath, IOFLAG_READ, IStorage::TYPE_SAVE);
	if(File == nullptr)
		return;

	char *pData = io_read_all_str(File);
	io_close(File);
	if(pData == nullptr)
		return;

	int Count = 0;
	const char *pLine = pData;
	while(pLine != nullptr && pLine[0] != '\0')
	{
		float X1 = 0.0f, Y1 = 0.0f, X2 = 0.0f, Y2 = 0.0f;
		if(sscanf(pLine, "%f %f %f %f", &X1, &Y1, &X2, &Y2) == 4)
		{
			SFarmZone Z;
			Z.m_Min = vec2(std::min(X1, X2), std::min(Y1, Y2));
			Z.m_Max = vec2(std::max(X1, X2), std::max(Y1, Y2));
			m_vFarmZones.push_back(Z);
			Count++;
		}
		const char *pNext = str_find(pLine, "\n");
		if(pNext == nullptr)
			break;
		pLine = pNext + 1;
	}
	free(pData);

	char aBuf[128];
	str_format(aBuf, sizeof(aBuf), "Загружено фарм-зон: %d", Count);
	Print(aBuf);
}

void CMacros::ChooseFarmDestination()
{
	FarmZonesLoad();
	if(m_vFarmZones.empty())
		return;

	const vec2 Pos = BotLocalPos();

	int BestFree = -1;
	int BestOccupied = -1;
	float BestFreeDist = 1.0e30f;
	float BestOccupiedDist = 1.0e30f;

	for(int i = 0; i < (int)m_vFarmZones.size(); i++)
	{
		const vec2 Center = m_vFarmZones[i].Center();
		const float Dist = distance(Pos, Center);
		if(FarmZoneOccupied(i))
		{
			if(Dist < BestOccupiedDist)
			{
				BestOccupiedDist = Dist;
				BestOccupied = i;
			}
		}
		else
		{
			if(Dist < BestFreeDist)
			{
				BestFreeDist = Dist;
				BestFree = i;
			}
		}
	}

	const int Chosen = BestFree >= 0 ? BestFree : BestOccupied;
	if(Chosen < 0)
		return;

	m_ChosenFarm = Chosen;
	m_BotDest = m_vFarmZones[Chosen].Center();
	m_BotHasDest = true;

	char aBuf[200];
	str_format(aBuf, sizeof(aBuf), "Бот: цель — фарм #%d %s (%.0f, %.0f)", Chosen + 1,
		BestFree >= 0 ? "свободен" : "занят, свободных нет", m_BotDest.x, m_BotDest.y);
	SetStatus(aBuf);
	Print(aBuf);
}

void CMacros::ConFarmClear(IConsole::IResult *pResult, void *pUser)
{
	((CMacros *)pUser)->FarmZonesClear();
}

// ── Консольные команды ───────────────────────────────────────────────────────

void CMacros::ConRecord(IConsole::IResult *pResult, void *pUser)
{
	((CMacros *)pUser)->StartRecording();
}

void CMacros::ConStop(IConsole::IResult *pResult, void *pUser)
{
	((CMacros *)pUser)->Stop();
}

void CMacros::ConPlay(IConsole::IResult *pResult, void *pUser)
{
	((CMacros *)pUser)->Play();
}

void CMacros::ConSync(IConsole::IResult *pResult, void *pUser)
{
	((CMacros *)pUser)->SyncToNearest();
}

void CMacros::ConSave(IConsole::IResult *pResult, void *pUser)
{
	CMacros *pThis = (CMacros *)pUser;
	pThis->Save(pResult->NumArguments() > 0 ? pResult->GetString(0) : "");
}

void CMacros::ConLoad(IConsole::IResult *pResult, void *pUser)
{
	CMacros *pThis = (CMacros *)pUser;
	if(pResult->NumArguments() < 1)
	{
		pThis->Print("Использование: macro_load <имя>");
		return;
	}
	pThis->Load(pResult->GetString(0));
}

void CMacros::ConList(IConsole::IResult *pResult, void *pUser)
{
	((CMacros *)pUser)->PrintList();
}

void CMacros::ConDelete(IConsole::IResult *pResult, void *pUser)
{
	CMacros *pThis = (CMacros *)pUser;
	if(pResult->NumArguments() < 1)
	{
		pThis->Print("Использование: macro_delete <имя>");
		return;
	}
	pThis->Delete(pResult->GetString(0));
}

void CMacros::ConLoop(IConsole::IResult *pResult, void *pUser)
{
	CMacros *pThis = (CMacros *)pUser;
	pThis->m_Loop = pResult->NumArguments() > 0 ? pResult->GetInteger(0) != 0 : !pThis->m_Loop;
	pThis->SetStatus(pThis->m_Loop ? "Луп включён" : "Луп выключен");
}

void CMacros::ConAutoSync(IConsole::IResult *pResult, void *pUser)
{
	CMacros *pThis = (CMacros *)pUser;
	pThis->m_AutoSync = pResult->NumArguments() > 0 ? pResult->GetInteger(0) != 0 : !pThis->m_AutoSync;
	pThis->SetStatus(pThis->m_AutoSync ? "Автосинк включён" : "Автосинк выключен");
}

void CMacros::ConTolerance(IConsole::IResult *pResult, void *pUser)
{
	CMacros *pThis = (CMacros *)pUser;
	if(pResult->NumArguments() < 1)
	{
		char aBuf[64];
		str_format(aBuf, sizeof(aBuf), "Порог: %d юнитов", pThis->m_Tolerance);
		pThis->Print(aBuf);
		return;
	}
	pThis->SetTolerance(pResult->GetInteger(0));
}

void CMacros::ConBot(IConsole::IResult *pResult, void *pUser)
{
	CMacros *pThis = (CMacros *)pUser;
	if(pResult->NumArguments() >= 2)
		pThis->BotSetDest(vec2(pResult->GetFloat(0), pResult->GetFloat(1)), true);
	else
		pThis->BotToggle();
}

void CMacros::ConBotDest(IConsole::IResult *pResult, void *pUser)
{
	CMacros *pThis = (CMacros *)pUser;
	if(pResult->NumArguments() < 2)
	{
		if(pThis->m_BotHasDest)
		{
			char aBuf[128];
			str_format(aBuf, sizeof(aBuf), "Точка бота: (%.0f, %.0f)", pThis->m_BotDest.x, pThis->m_BotDest.y);
			pThis->Print(aBuf);
		}
		else
			pThis->Print("Точка бота не задана: macro_bot_dest <x> <y>");
		return;
	}
	pThis->BotSetDest(vec2(pResult->GetFloat(0), pResult->GetFloat(1)), false);
}

void CMacros::ConBotRadius(IConsole::IResult *pResult, void *pUser)
{
	CMacros *pThis = (CMacros *)pUser;
	if(pResult->NumArguments() < 1)
	{
		char aBuf[64];
		str_format(aBuf, sizeof(aBuf), "Радиус прибытия: %d юнитов", pThis->m_BotArriveRadius);
		pThis->Print(aBuf);
		return;
	}
	pThis->BotSetArriveRadius(pResult->GetInteger(0));
}

void CMacros::ConBotLoop(IConsole::IResult *pResult, void *pUser)
{
	CMacros *pThis = (CMacros *)pUser;
	pThis->BotSetLoop(pResult->NumArguments() > 0 ? pResult->GetInteger(0) != 0 : !pThis->m_BotLoop);
}

void CMacros::ConBotPaths(IConsole::IResult *pResult, void *pUser)
{
	((CMacros *)pUser)->BotPrintPaths();
}

void CMacros::ConFolder(IConsole::IResult *pResult, void *pUser)
{
	CMacros *pThis = (CMacros *)pUser;
	char aFolder[IO_MAX_PATH_LENGTH];
	pThis->Storage()->GetCompletePath(IStorage::TYPE_SAVE, MACRO_FOLDER, aFolder, sizeof(aFolder));
	char aBuf[IO_MAX_PATH_LENGTH + 64];
	str_format(aBuf, sizeof(aBuf), "Папка макросов: %s", aFolder);
	pThis->Print(aBuf);
	pThis->Client()->ViewFile(aFolder);
}

void CMacros::ConBotReset(IConsole::IResult *pResult, void *pUser)
{
	CMacros *pThis = (CMacros *)pUser;
	const bool On = pResult->NumArguments() > 0 ? pResult->GetInteger(0) != 0 : !pThis->m_BotAutoReset;
	pThis->BotSetAutoReset(On);
}

void CMacros::ConBotResetDist(IConsole::IResult *pResult, void *pUser)
{
	CMacros *pThis = (CMacros *)pUser;
	if(pResult->NumArguments() < 1)
	{
		char aBuf[96];
		str_format(aBuf, sizeof(aBuf), "Порог ресета: %d юнитов", pThis->m_BotResetDist);
		pThis->Print(aBuf);
		return;
	}
	pThis->BotSetResetDist(pResult->GetInteger(0));
}
