/* DDNet macro recorder/player — запись и воспроизведение ввода по тикам.
 *
 * + Бот маршрутов:
 *   - библиотека заранее записанных макросов-маршрутов, ведущих к точке назначения;
 *   - бот выбирает один из маршрутов (в разном порядке), при блокировке —
 *     переключается на другой;
 *   - при сбитии с маршрута возвращается на него «умным» поиском пути (A* по тайлам)
 *     и продолжает воспроизведение с нужного кадра.
 */
#ifndef GAME_CLIENT_COMPONENTS_MACROS_H
#define GAME_CLIENT_COMPONENTS_MACROS_H

#include <base/vmath.h>

#include <engine/console.h>

#include <game/client/component.h>

#include <generated/protocol.h>

#include <memory>
#include <string>
#include <vector>

class CMacros : public CComponent
{
public:
	static constexpr int TICK_SPEED = 50;
	static constexpr int MAX_FRAMES = TICK_SPEED * 60 * 10; // 10 минут
	static constexpr int MACRO_PLAYER = 0; // слот 0 = «основа» (главная тишка); макрос всегда ведёт её

	struct SFrame
	{
		CNetObj_PlayerInput m_Input;
		vec2 m_Pos;
	};

	// Сохранённый макрос: файл на диске (ASCII-имя) + отображаемое имя (UTF-8, хранится в файле)
	struct SMacroEntry
	{
		std::string m_File;
		std::string m_Display;
	};

	// Зона-«фарм» на карте: прямоугольник в мировых координатах
	struct SFarmZone
	{
		vec2 m_Min = vec2(0.0f, 0.0f);
		vec2 m_Max = vec2(0.0f, 0.0f);

		vec2 Center() const { return (m_Min + m_Max) * 0.5f; }
		bool Contains(vec2 Pos) const
		{
			return Pos.x >= m_Min.x && Pos.x <= m_Max.x && Pos.y >= m_Min.y && Pos.y <= m_Max.y;
		}
	};

	// «Болванчик» — стоящая на месте фейковая тишка (для проверки фармов)
	struct SFakeTee
	{
		vec2 m_Pos = vec2(0.0f, 0.0f);
	};

	int FakeTeeCount() const { return (int)m_vFakeTees.size(); }
	const SFakeTee *FakeTee(int Index) const;
	void FakeTeeAdd(vec2 Pos);
	void FakeTeeClear();
	static void ConFakeTee(IConsole::IResult *pResult, void *pUser);
	static void ConFakeTeeHere(IConsole::IResult *pResult, void *pUser);
	static void ConFakeTeeClear(IConsole::IResult *pResult, void *pUser);

	// ── Фарм-зоны ─────────────────────────────────────────────────────────
	int FarmZoneCount() const { return (int)m_vFarmZones.size(); }
	const SFarmZone *FarmZone(int Index) const;
	void FarmZonesAdd(vec2 A, vec2 B);
	void FarmZonesRemoveAt(int Index);
	void FarmZonesClear();
	void FarmZonesSave() const;
	void FarmZonesLoad();
	bool FarmZoneOccupied(int Index) const;
	bool PointOccupied(vec2 Pos, float Radius) const;
	bool PathBlocked(const std::vector<SFrame> &vFrames, float Radius) const;
	int FarmZoneAt(vec2 WorldPos) const;
	int ChosenFarm() const { return m_ChosenFarm; }
	bool BotFarmsBusy() const { return m_BotFarmsBusy; }
	void ChooseFarmDestination();

	CMacros();
	~CMacros();

	int Sizeof() const override { return sizeof(*this); }
	void OnConsoleInit() override;
	void OnReset() override;

	bool IsRecording() const { return m_Recording; }
	bool IsPlaying() const { return m_Playing; }
	bool Loop() const { return m_Loop; }
	bool AutoSync() const { return m_AutoSync; }
	int Tolerance() const { return m_Tolerance; }
	int FrameCount() const { return (int)m_vFrames.size(); }
	int PlayPos() const { return m_PlayPos; }
	const char *LoadedName() const { return m_aLoadedName; }
	const char *LoadedDisplay() const { return m_aLoadedDisplay; }
	const char *Status() const { return m_aStatus; }
	const char *MapName() const { return m_aMapName; }
	const char *Selected() const { return m_aSelectedName; }

	void SetLoop(bool Loop) { m_Loop = Loop; }
	void SetAutoSync(bool AutoSync) { m_AutoSync = AutoSync; }
	void SetTolerance(int Tolerance);
	void Select(const char *pName);

	void StartRecording();
	void Stop();
	void Save(const char *pName);
	bool Load(const char *pName);
	void Play();
	void SyncToNearest();
	void Delete(const char *pName);
	void PrintList() const;
	std::vector<std::string> ListMacros() const;
	std::vector<SMacroEntry> ListMacroEntries() const;
	bool FindMacroFile(const char *pName, char *pOutFile, int OutSize) const;

	// Вызывается из CGameClient::OnSnapInput для ввода основного игрока.
	void OnLocalInput(int *pData, int &Size);

	// ── Бот маршрутов ─────────────────────────────────────────────────────
	enum EBotState
	{
		BOT_OFF = 0,
		BOT_PLAYING, // воспроизводим выбранный макрос-маршрут
		BOT_RECOVERING, // возвращаемся на маршрут (A* по тайлам карты)
		BOT_NAVIGATING, // чистый A* до точки (нет подходящих макросов)
		BOT_ARRIVED, // дошли до точки назначения
		BOT_WAITING, // все маршруты заблокированы — ждём и пробуем снова
		BOT_CLEARING, // расчищаем путь: скидываем стоящего на маршруте
	};

	bool BotEnabled() const { return m_BotEnabled; }
	int BotState() const { return (int)m_BotState; }
	bool BotHasDest() const { return m_BotHasDest; }
	vec2 BotDest() const { return m_BotDest; }
	int BotPathCount() const { return (int)m_vBotPaths.size(); }
	const char *BotPathName() const { return m_aBotPathName; }
	int BotArriveRadius() const { return m_BotArriveRadius; }
	bool BotLoop() const { return m_BotLoop; }
	bool BotAutoReset() const { return m_BotAutoReset; }
	bool BotWaitingRespawn() const { return m_BotWaitingRespawn; }
	int BotResetDist() const { return m_BotResetDist; }
	bool IsBusy() const { return m_Recording || m_Playing || m_BotEnabled; }

	bool GetLoadedEnd(vec2 &Out) const;

	void BotToggle();
	void BotSetDest(vec2 Dest, bool Enable);
	void BotSetArriveRadius(int Radius);
	void BotSetLoop(bool Loop);
	void BotSetAutoReset(bool On);
	void BotSetResetDist(int Dist);
	void BotStop();
	void BotPrintPaths() const;

	static void ConRecord(IConsole::IResult *pResult, void *pUser);
	static void ConStop(IConsole::IResult *pResult, void *pUser);
	static void ConPlay(IConsole::IResult *pResult, void *pUser);
	static void ConSync(IConsole::IResult *pResult, void *pUser);
	static void ConSave(IConsole::IResult *pResult, void *pUser);
	static void ConLoad(IConsole::IResult *pResult, void *pUser);
	static void ConList(IConsole::IResult *pResult, void *pUser);
	static void ConDelete(IConsole::IResult *pResult, void *pUser);
	static void ConLoop(IConsole::IResult *pResult, void *pUser);
	static void ConAutoSync(IConsole::IResult *pResult, void *pUser);
	static void ConTolerance(IConsole::IResult *pResult, void *pUser);
	static void ConBot(IConsole::IResult *pResult, void *pUser);
	static void ConBotDest(IConsole::IResult *pResult, void *pUser);
	static void ConBotRadius(IConsole::IResult *pResult, void *pUser);
	static void ConBotLoop(IConsole::IResult *pResult, void *pUser);
	static void ConBotPaths(IConsole::IResult *pResult, void *pUser);
	static void ConBotReset(IConsole::IResult *pResult, void *pUser);
	static void ConBotResetDist(IConsole::IResult *pResult, void *pUser);
	static void ConFarmClear(IConsole::IResult *pResult, void *pUser);
	static void ConFolder(IConsole::IResult *pResult, void *pUser);

private:
	bool m_Recording = false;
	bool m_Playing = false;
	bool m_Loop = false;
	bool m_AutoSync = true;
	bool m_BufferDirty = false; // в буфере есть несохранённая запись
	int m_Tolerance = 128;
	int m_PlayPos = 0;
	int m_SkipChecks = 0;
	int m_LastTick = -1;
	char m_aLoadedName[64] = "";
	char m_aLoadedDisplay[64] = "";
	char m_aSelectedName[64] = "";
	char m_aMapName[64] = "";
	char m_aMapSha[65] = "";
	char m_aStatus[192] = "";
	std::vector<SFrame> m_vFrames;

	void Print(const char *pMsg) const;
	void SetStatus(const char *pMsg);
	void RecordFrame(int Delta);
	void PlayFrame(int *pData, int &Size, int Delta);
	bool FindNearestFrame(vec2 Pos, int &OutIndex, float &OutDist) const;
	static bool FindNearestFrameIn(const std::vector<SFrame> &vFrames, vec2 Pos, int &OutIndex, float &OutDist);
	static void MakePath(const char *pName, char *pBuf, int BufSize);
	static void SanitizeName(const char *pName, char *pBuf, int BufSize);
	static void NormalizeName(const char *pName, char *pBuf, int BufSize);
	bool LoadFileFrames(const char *pName, char *pMapName, int MapNameSize, char *pMapSha, int MapShaSize, char *pDisplay, int DisplaySize, std::vector<SFrame> &vFrames) const;
	bool ReadMacroHeader(const char *pName, char *pDisplay, int DisplaySize) const;
	static void CleanDisplayName(const char *pName, char *pBuf, int BufSize);

	// ── Бот маршрутов ─────────────────────────────────────────────────────
	struct SBotPath
	{
		std::string m_Name;
		std::vector<SFrame> m_vFrames;
		bool m_Blocked = false;
		bool m_ShaMatch = false;
		int64_t m_BlockedUntil = 0;
	};
	struct SBotSearch; // определён в macros.cpp

	static constexpr int BOT_MAX_PATHS = 16;
	static constexpr int BOT_DEST_MATCH = 448; // конец маршрута ближе этого — подходит к точке
	static constexpr int BOT_JOIN_TOLERANCE = 1024; // макс. дистанция входа на маршрут (32 тайла)
	static constexpr int BOT_LOOKAHEAD = 45; // кадров вперёд — точка возврата на маршрут
	static constexpr int BOT_BLOCK_TIME_S = 20; // пауза для заблокированного маршрута
	static constexpr int BOT_RECOVER_TIMEOUT_TICKS = TICK_SPEED * 60; // 60 с на возврат
	static constexpr int BOT_MAX_REPLANS = 3; // лимит перепрокладывания чистого A*
	static constexpr int BOT_PLAYING_STALL_TICKS = TICK_SPEED * 4; // 4 с без прогресса = маршрут заблокирован
	static constexpr int BOT_AUTOSYNC_WINDOW = 100; // автосинк ищет кадр только рядом (±кадров)
	static constexpr float BOT_PATH_BLOCK_RADIUS = 48.0f; // кто-то ближе к маршруту — путь занят

	// фарм-зоны (размечаются в редакторе, хранятся по версии карты)
	std::vector<SFarmZone> m_vFarmZones;
	std::vector<SFakeTee> m_vFakeTees;
	int m_ChosenFarm = -1;
	bool m_BotFarmsBusy = false; // все фармы с маршрутами заняты — бот стоит
	char m_aFarmSha[65] = "";

	// кеш всех маршрутов текущей карты (не читаем файлы при каждом пересборе)
	std::vector<SBotPath> m_vBotLibraryCache;
	char m_aBotLibrarySha[65] = "";
	int m_BotLibraryCount = -1;

	// свободные фармы (по возрастанию дистанции) и текущая попытка выбора
	std::vector<vec2> m_vFreeFarmCandidates;
	int m_BotFarmPickOffset = 0;
	int m_BotFreeFarmCount = 0;
	int m_BotPathBlockedTries = 0;

	// кеш сетки коллизий для поиска пути (bit 1 = solid, bit 2 = death, bit 4 = freeze)
	std::vector<unsigned char> m_aBotCellFlags;
	int m_BotGridW = 0;
	int m_BotGridH = 0;
	char m_aBotGridSha[65] = "";
	void BotEnsureGrid();

	bool m_BotEnabled = false;
	EBotState m_BotState = BOT_OFF;
	bool m_BotHasDest = false;
	vec2 m_BotDest = vec2(0.0f, 0.0f);
	bool m_BotLoop = false;
	bool m_BotAutoReset = true; // при сбитии/смерти — респаун и повтор маршрута
	bool m_BotWaitingRespawn = false; // ждём респаун для перезапуска маршрута
	int64_t m_BotLastResetTime = 0; // анти-спам kill
	int m_BotFrozenTicks = 0; // тиков подряд во фризе (для ресета, если застрял)
	int m_BotFrozenOffRouteTicks = 0; // из них — сбит с маршрута
	int m_BotClearTicks = 0; // сколько тиков расчищаем путь
	int m_BotClearBlocker = -1; // client id того, кого скидываем
	int m_BotClearCheckTicks = 0; // троттлинг проверки «кто-то впереди»

	void BotTryClearing();
	void BotDriveClearing(int *pData, int &Size);
	int m_BotResetDist = 96; // отклонение от маршрута, после которого — ресет
	int m_BotArriveRadius = 96;
	std::vector<SBotPath> m_vBotPaths;
	std::vector<int> m_vBotOrder; // перемешанный порядок обхода маршрутов
	int m_BotOrderPos = 0;
	int m_BotPathIndex = -1;
	char m_aBotPathName[64] = "";
	int m_BotRecoverIndex = -1; // кадр маршрута, на который возвращаемся
	int m_BotRecoverTries = 0; // попытки возврата (сначала вперёд, потом ближайший кадр)
	int m_BotProgressPos = -1; // последний кадр, до которого дошло воспроизведение
	int m_BotProgressTicks = 0; // тиков без прогресса по маршруту
	int m_BotStateTicks = 0; // тиков в текущем состоянии (таймауты)
	int m_BotReplans = 0; // счётчик перепрокладывания чистого A*
	int m_BotStuckTicks = 0;
	vec2 m_BotStuckPos = vec2(0.0f, 0.0f);
	int64_t m_BotRetryTime = 0;
	std::unique_ptr<SBotSearch> m_pBotSearch;
	int m_BotWayIndex = 0;

	void BotStart(vec2 Dest);
	void BotTick(int *pData, int &Size, int Delta);
	void BotDoReset(const char *pReason);
	void BotRestartRoute();
	void BotBuildLibrary();
	bool BotPickPath();
	void BotEnterRecovery(int FromPlayPos);
	void BotStartSearch(vec2 From, vec2 To, int RecoverIndex);
	void BotStepSearch(int Budget);
	void BotDrive(int *pData, int &Size);
	void BotSearchReached();
	void BotFailPath(const char *pReason);
	void BotOnPlaybackEnded();
	void BotResumePlayback(int FrameIndex);
	void BotClearSearch();
	vec2 BotLocalPos() const;
	vec2 BotLocalVel() const;
	vec2 TeePos() const;
	bool BotTeeFrozen() const;
	bool BotOnGround() const;
	bool BotCellSolid(int Tx, int Ty) const;
	bool BotCellDeath(int Tx, int Ty) const;
};

#endif
