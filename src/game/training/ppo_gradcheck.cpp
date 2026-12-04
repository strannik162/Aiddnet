/* Проверка градиентов ядра PPO против эталона PyTorch.

   make_gradcheck.py готовит два файла:
     graddata.bin — размеры, веса, входы и dOut
     gradref.bin  — градиенты, посчитанные torch.autograd
   Здесь мы считаем свои градиенты тем же Forward/Backward и сравниваем.

   Численные разницы тут не подходят: у ReLU излом, и конечная разность рядом
   с нулём врёт (проверено — даёт ложные 100% ошибки). Эталон torch — сверка
   того же самого выражения.

   Запуск: DDNet-PPOCheck.exe <папка с graddata.bin и gradref.bin>
*/

#include "ppo_core.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace Ppo;

static bool ReadBlock(std::FILE *pFile, std::vector<float> &vData)
{
	int Count = 0;
	if(std::fread(&Count, sizeof(int), 1, pFile) != 1)
		return false;
	if(Count < 0 || Count > 100000000)
		return false;
	vData.resize(size_t(Count));
	if(Count > 0 && std::fread(vData.data(), sizeof(float), size_t(Count), pFile) != size_t(Count))
		return false;
	return true;
}

static double Rel(double a, double b)
{
	return std::fabs(a - b) / std::max(1e-6, std::max(std::fabs(a), std::fabs(b)));
}

int main(int argc, char **argv)
{
	std::string Dir = ".";
	for(int i = 1; i < argc; i++)
	{
		if(argv[i][0] != '-')
			Dir = argv[i];
	}
	const std::string DataPath = Dir + "/graddata.bin";
	const std::string RefPath = Dir + "/gradref.bin";

	std::FILE *pData = std::fopen(DataPath.c_str(), "rb");
	std::FILE *pRef = std::fopen(RefPath.c_str(), "rb");
	if(pData == nullptr || pRef == nullptr)
	{
		std::printf("[!] не нашёл %s / %s\n", DataPath.c_str(), RefPath.c_str());
		std::printf("    Сгенерируйте эталон: py -3.14 ai_sumo/make_gradcheck.py\n");
		return 2;
	}

	std::vector<float> aDims, aHeads, aDecay, aGrid, aScal, aHShort, aHLong, aDOut;
	if(!ReadBlock(pData, aDims) || !ReadBlock(pData, aHeads) || !ReadBlock(pData, aDecay) ||
		!ReadBlock(pData, aGrid) || !ReadBlock(pData, aScal) || !ReadBlock(pData, aHShort) ||
		!ReadBlock(pData, aHLong) || !ReadBlock(pData, aDOut))
	{
		std::printf("[!] graddata.bin повреждён\n");
		return 2;
	}
	if(aDims.size() < 4)
	{
		std::printf("[!] graddata.bin: нет размеров\n");
		return 2;
	}

	SShape Shape;
	Shape.m_GridInputs = int(aDims[0]);
	Shape.m_NumScalars = int(aDims[1]);
	Shape.m_Hidden = int(aDims[2]);
	Shape.m_NumHeads = int(aDims[3]);
	for(int i = 0; i < Shape.m_NumHeads && size_t(i) < aHeads.size(); i++)
		Shape.m_aHeadSizes[i] = int(aHeads[size_t(i)]);
	Shape.m_Memory = true;
	Shape.m_LongDecay = aDecay.empty() ? 0.995f : aDecay[0];

	std::printf("\n=== сверка градиентов с эталоном torch ===\n");
	std::printf("сеть: grid=%d, scalars=%d, hidden=%d, heads=%d\n",
		Shape.m_GridInputs, Shape.m_NumScalars, Shape.m_Hidden, Shape.m_NumHeads);

	SParams P;
	P.m_HeadW.assign(size_t(Shape.m_NumHeads), {});
	P.m_HeadB.assign(size_t(Shape.m_NumHeads), {});

	std::vector<std::pair<const char *, std::vector<float> *>> aTensors = {
		{"fc_grid.w", &P.m_FcGridW}, {"fc_grid.b", &P.m_FcGridB},
		{"fc_scal.w", &P.m_FcScalW}, {"fc_scal.b", &P.m_FcScalB},
		{"trunk.w", &P.m_TrunkW}, {"trunk.b", &P.m_TrunkB},
		{"gru.wih", &P.m_GruWIh}, {"gru.whh", &P.m_GruWHh},
		{"gru.bih", &P.m_GruBIh}, {"gru.bhh", &P.m_GruBHh},
		{"value.w", &P.m_ValueW}, {"value.b", &P.m_ValueB}};
	std::vector<std::pair<const char *, std::vector<float> *>> aHeadTensors;
	for(int h = 0; h < Shape.m_NumHeads; h++)
	{
		aHeadTensors.push_back({"head.w", &P.m_HeadW[size_t(h)]});
		aHeadTensors.push_back({"head.b", &P.m_HeadB[size_t(h)]});
	}

	std::vector<float> aBuf;
	int Loaded = 0;
	for(auto &t : aTensors)
	{
		if(!ReadBlock(pData, aBuf))
		{
			std::printf("[!] данных меньше, чем параметров\n");
			return 2;
		}
		*t.second = aBuf;
		Loaded++;
	}
	for(auto &t : aHeadTensors)
	{
		if(!ReadBlock(pData, aBuf))
		{
			std::printf("[!] данных меньше, чем параметров (головы)\n");
			return 2;
		}
		*t.second = aBuf;
		Loaded++;
	}
	std::printf("загружено тензоров: %d, параметров: %zu\n", Loaded, P.Count());

	if(aGrid.size() != size_t(Shape.m_GridInputs) || aScal.size() != size_t(Shape.m_NumScalars) ||
		aHShort.size() != size_t(Shape.m_Hidden) || aHLong.size() != size_t(Shape.m_Hidden) ||
		aDOut.size() != size_t(Shape.OutSize()))
	{
		std::printf("[!] размеры входов не совпали (dOut=%zu, ожидал %d)\n", aDOut.size(), Shape.OutSize());
		return 2;
	}

	SForward F;
	Forward(Shape, P, aGrid.data(), aScal.data(), aHShort.data(), aHLong.data(), F);

	SGrads G;
	G.m_G = P;
	G.Zero(Shape);
	Backward(Shape, P, aGrid.data(), aScal.data(), aHShort.data(), aHLong.data(), F, aDOut.data(), G);

	std::vector<std::pair<const char *, std::vector<float> *>> aOurGrads = {
		{"fc_grid.w", &G.m_G.m_FcGridW}, {"fc_grid.b", &G.m_G.m_FcGridB},
		{"fc_scal.w", &G.m_G.m_FcScalW}, {"fc_scal.b", &G.m_G.m_FcScalB},
		{"trunk.w", &G.m_G.m_TrunkW}, {"trunk.b", &G.m_G.m_TrunkB},
		{"gru.wih", &G.m_G.m_GruWIh}, {"gru.whh", &G.m_G.m_GruWHh},
		{"gru.bih", &G.m_G.m_GruBIh}, {"gru.bhh", &G.m_G.m_GruBHh},
		{"value.w", &G.m_G.m_ValueW}, {"value.b", &G.m_G.m_ValueB}};
	std::vector<std::pair<const char *, std::vector<float> *>> aOurHeadGrads;
	for(int h = 0; h < Shape.m_NumHeads; h++)
	{
		aOurHeadGrads.push_back({"head.w", &G.m_G.m_HeadW[size_t(h)]});
		aOurHeadGrads.push_back({"head.b", &G.m_G.m_HeadB[size_t(h)]});
	}

	double MaxRel = 0.0, SumAbs = 0.0;
	long long Count = 0;
	const char *pWorst = "";
	int WorstIdx = -1;
	double WorstOurs = 0.0, WorstRef = 0.0;

	auto Compare = [&](const char *pName, const std::vector<float> &Ours) {
		std::vector<float> Ref;
		if(!ReadBlock(pRef, Ref) || Ref.size() != Ours.size())
		{
			std::printf("[!] эталон не совпал по размеру: %s\n", pName);
			return;
		}
		for(size_t i = 0; i < Ours.size(); i++)
		{
			const double r = Rel(Ours[i], Ref[i]);
			SumAbs += std::fabs(double(Ours[i]) - double(Ref[i]));
			if(r > MaxRel)
			{
				MaxRel = r;
				pWorst = pName;
				WorstIdx = int(i);
				WorstOurs = Ours[i];
				WorstRef = Ref[i];
			}
			Count++;
		}
	};

	for(auto &t : aOurGrads)
		Compare(t.first, *t.second);
	for(auto &t : aOurHeadGrads)
		Compare(t.first, *t.second);

	std::printf("сравнено параметров: %lld\n", Count);
	std::printf("средняя абсолютная ошибка: %.3e\n", SumAbs / double(std::max<long long>(1, Count)));
	std::printf("макс. относительная ошибка: %.3e (%s[%d]: наше %.6e, torch %.6e)\n",
		MaxRel, pWorst, WorstIdx, WorstOurs, WorstRef);
	if(MaxRel < 1e-4)
		std::printf("РЕЗУЛЬТАТ: ГРАДИЕНТЫ СОВПАДАЮТ С TORCH (ошибка %.1e)\n", MaxRel);
	else
		std::printf("РЕЗУЛЬТАТ: РАСХОЖДЕНИЕ — backprop надо править\n");

	std::fclose(pData);
	std::fclose(pRef);
	return MaxRel < 1e-4 ? 0 : 1;
}
