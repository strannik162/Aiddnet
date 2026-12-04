#ifndef GAME_SERVER_AI_PLAYER_H
#define GAME_SERVER_AI_PLAYER_H

class CGameContext;

// Подключает обученного ИИ-персонажа к обычному серверу.
// Вызывается один раз после загрузки карты (CGameContext::OnInit).
void AiPlayer_Init(CGameContext *pGame);

// Один тик: строит наблюдение, считает политику, применяет ввод.
// Вызывается из CGameContext::OnTick() до обновления мира.
void AiPlayer_Tick();

// Учёт попаданий по ти — нужен среде обучения для награды за толчки.
void AiHits_Record(int Attacker);
// Забрать и обнулить счётчик попаданий клиента.
int AiHits_Take(int ClientId);

// Запись «тени» выбранного игрока и того, кто ввёл команду.
void AiGhost_StartRecording(CGameContext *pGame, int TargetClientId, int SelfClientId);
void AiGhost_StopRecording();

#endif
