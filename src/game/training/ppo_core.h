/* Ядро обучения на C++: сеть (MLP + GRU), прямой/обратный проход, Adam.

   Сделано так, чтобы полностью убрать Python и torch из цикла обучения:
   веса — плоские float-массивы, градиенты — тоже, всё считается циклами,
   которые компилятор нормально векторизует.

   Архитектура ровно та же, что в серверном инференсе (ai_player.cpp):
     fc_grid:   grid_inputs -> H          (ReLU)
     fc_scal:   num_scalars -> 64         (ReLU)
     trunk:     H + 64 + H(long) -> H     (ReLU)
     gru:       H -> H                    (краткосрочная память)
     feat = trunk + gru
     heads[i]:  H -> n_i (по одной на каждую голову действий)
     value:     H -> 1
*/

#ifndef TRAINING_PPO_CORE_H
#define TRAINING_PPO_CORE_H


#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

namespace Ppo
{
	constexpr int MAX_HEADS = 8;

	struct SShape
	{
		int m_GridInputs = 0;
		int m_NumScalars = 0;
		int m_Hidden = 0;
		int m_ScalHidden = 64;
		int m_NumHeads = 0;
		int m_aHeadSizes[MAX_HEADS] = {};
		bool m_Memory = true;
		float m_LongDecay = 0.995f;

		int TrunkInputs() const { return m_Hidden + m_ScalHidden + (m_Memory ? m_Hidden : 0); }
		int OutSize() const
		{
			int Total = 1; // value
			for(int i = 0; i < m_NumHeads; i++)
				Total += m_aHeadSizes[i];
			return Total;
		}
	};

	// Все параметры плоским массивом: удобно для сохранения и Adam.
	struct SParams
	{
		std::vector<float> m_FcGridW, m_FcGridB;
		std::vector<float> m_FcScalW, m_FcScalB;
		std::vector<float> m_TrunkW, m_TrunkB;
		std::vector<float> m_GruWIh, m_GruWHh, m_GruBIh, m_GruBHh;
		std::vector<std::vector<float>> m_HeadW, m_HeadB;
		std::vector<float> m_ValueW, m_ValueB;

		void Init(const SShape &Shape, std::mt19937 &Rng)
		{
			const int H = Shape.m_Hidden;
			const int GI = Shape.m_GridInputs;
			const int S = Shape.m_NumScalars;
			const int SH = Shape.m_ScalHidden;
			const int TI = Shape.TrunkInputs();

			auto Rand = [&](std::vector<float> &v, size_t n, float scale) {
				v.resize(n);
				std::normal_distribution<float> Dist(0.0f, scale);
				for(auto &x : v)
					x = Dist(Rng);
			};
			const float ScaleGrid = std::sqrt(2.0f / float(GI));
			const float ScaleScal = std::sqrt(2.0f / float(S));
			const float ScaleTrunk = std::sqrt(2.0f / float(TI));

			Rand(m_FcGridW, size_t(H) * GI, ScaleGrid);
			m_FcGridB.assign(H, 0.0f);
			Rand(m_FcScalW, size_t(SH) * S, ScaleScal);
			m_FcScalB.assign(SH, 0.0f);
			Rand(m_TrunkW, size_t(H) * TI, ScaleTrunk);
			m_TrunkB.assign(H, 0.0f);

			m_HeadW.assign(Shape.m_NumHeads, {});
			m_HeadB.assign(Shape.m_NumHeads, {});
			for(int h = 0; h < Shape.m_NumHeads; h++)
			{
				const int N = Shape.m_aHeadSizes[h];
				Rand(m_HeadW[h], size_t(N) * H, std::sqrt(2.0f / float(H)));
				m_HeadB[h].assign(N, 0.0f);
			}
			Rand(m_ValueW, size_t(H), std::sqrt(2.0f / float(H)));
			m_ValueB.assign(1, 0.0f);

			if(Shape.m_Memory)
			{
				// GRU стартует с нуля: память подключается постепенно
				// (в паре с остаточной связью feat = trunk + gru).
				const size_t Gates = size_t(3) * H;
				m_GruWIh.assign(Gates * H, 0.0f);
				m_GruWHh.assign(Gates * H, 0.0f);
				m_GruBIh.assign(Gates, 0.0f);
				m_GruBHh.assign(Gates, 0.0f);
			}
		}

		size_t Count() const
		{
			size_t n = m_FcGridW.size() + m_FcGridB.size() + m_FcScalW.size() + m_FcScalB.size() +
				   m_TrunkW.size() + m_TrunkB.size() + m_GruWIh.size() + m_GruWHh.size() +
				   m_GruBIh.size() + m_GruBHh.size() + m_ValueW.size() + m_ValueB.size();
			for(size_t i = 0; i < m_HeadW.size(); i++)
				n += m_HeadW[i].size() + m_HeadB[i].size();
			return n;
		}
	};

	// Буферы прямого прохода одного семпла (нужны для обратного).
	struct SForward
	{
		std::vector<float> m_aGridHidden, m_aScalHidden, m_aTrunkIn, m_aTrunk, m_aFeat;
		std::vector<float> m_aGI, m_aGH, m_aR, m_aZ, m_aN;
		std::vector<float> m_aOut; // все логиты голов + value
	};

	struct SGrads
	{
		SParams m_G;

		void Zero(const SShape &Shape)
		{
			auto Z = [](std::vector<float> &v) { std::fill(v.begin(), v.end(), 0.0f); };
			Z(m_G.m_FcGridW);
			Z(m_G.m_FcGridB);
			Z(m_G.m_FcScalW);
			Z(m_G.m_FcScalB);
			Z(m_G.m_TrunkW);
			Z(m_G.m_TrunkB);
			Z(m_G.m_GruWIh);
			Z(m_G.m_GruWHh);
			Z(m_G.m_GruBIh);
			Z(m_G.m_GruBHh);
			Z(m_G.m_ValueW);
			Z(m_G.m_ValueB);
			for(auto &v : m_G.m_HeadW)
				Z(v);
			for(auto &v : m_G.m_HeadB)
				Z(v);
			(void)Shape;
		}

		void InitShapes(const SShape &Shape)
		{
			SParams Empty;
			Empty.Init(Shape, *new std::mt19937(1));
			m_G = Empty;
			Zero(Shape);
		}
	};

	inline float Sigmoid(float x) { return 1.0f / (1.0f + std::exp(-x)); }

	// ------------------------------------------------------------------
	// Прямой проход: наблюдение (+ состояния памяти) -> логиты и value.
	// ------------------------------------------------------------------
	inline void Forward(const SShape &Shape, const SParams &P, const float *pGrid, const float *pScalars,
		const float *pHShort, const float *pHLong, SForward &F)
	{
		const int H = Shape.m_Hidden;
		const int SH = Shape.m_ScalHidden;
		const int GI = Shape.m_GridInputs;
		const int S = Shape.m_NumScalars;

		F.m_aGridHidden.assign(size_t(H), 0.0f);
		for(int o = 0; o < H; o++)
		{
			float Sum = P.m_FcGridB[size_t(o)];
			const float *pRow = P.m_FcGridW.data() + size_t(o) * GI;
			for(int i = 0; i < GI; i++)
				Sum += pRow[i] * pGrid[i];
			F.m_aGridHidden[size_t(o)] = Sum > 0.0f ? Sum : 0.0f;
		}

		F.m_aScalHidden.assign(size_t(SH), 0.0f);
		for(int o = 0; o < SH; o++)
		{
			float Sum = P.m_FcScalB[size_t(o)];
			const float *pRow = P.m_FcScalW.data() + size_t(o) * S;
			for(int i = 0; i < S; i++)
				Sum += pRow[i] * pScalars[i];
			F.m_aScalHidden[size_t(o)] = Sum > 0.0f ? Sum : 0.0f;
		}

		const int TI = Shape.TrunkInputs();
		F.m_aTrunkIn.assign(size_t(TI), 0.0f);
		for(int i = 0; i < H; i++)
			F.m_aTrunkIn[size_t(i)] = F.m_aGridHidden[size_t(i)];
		for(int i = 0; i < SH; i++)
			F.m_aTrunkIn[size_t(H + i)] = F.m_aScalHidden[size_t(i)];
		if(Shape.m_Memory)
			for(int i = 0; i < H; i++)
				F.m_aTrunkIn[size_t(H + SH + i)] = pHLong[i];

		F.m_aTrunk.assign(size_t(H), 0.0f);
		for(int o = 0; o < H; o++)
		{
			float Sum = P.m_TrunkB[size_t(o)];
			const float *pRow = P.m_TrunkW.data() + size_t(o) * TI;
			for(int i = 0; i < TI; i++)
				Sum += pRow[i] * F.m_aTrunkIn[size_t(i)];
			F.m_aTrunk[size_t(o)] = Sum > 0.0f ? Sum : 0.0f;
		}

		F.m_aFeat.assign(size_t(H), 0.0f);
		if(Shape.m_Memory)
		{
			const size_t Gates = size_t(3) * H;
			F.m_aGI.assign(Gates, 0.0f);
			F.m_aGH.assign(Gates, 0.0f);
			F.m_aR.assign(size_t(H), 0.0f);
			F.m_aZ.assign(size_t(H), 0.0f);
			F.m_aN.assign(size_t(H), 0.0f);
			for(size_t g = 0; g < Gates; g++)
			{
				float SumI = P.m_GruBIh[g];
				const float *pRowI = P.m_GruWIh.data() + g * H;
				for(int i = 0; i < H; i++)
					SumI += pRowI[i] * F.m_aTrunk[size_t(i)];

				float SumH = P.m_GruBHh[g];
				const float *pRowH = P.m_GruWHh.data() + g * H;
				for(int i = 0; i < H; i++)
					SumH += pRowH[i] * pHShort[i];

				F.m_aGI[g] = SumI;
				F.m_aGH[g] = SumH;
			}
			for(int i = 0; i < H; i++)
			{
				const float R = Sigmoid(F.m_aGI[size_t(i)] + F.m_aGH[size_t(i)]);
				const float Z = Sigmoid(F.m_aGI[size_t(H + i)] + F.m_aGH[size_t(H + i)]);
				const float N = std::tanh(F.m_aGI[size_t(2 * H + i)] + R * F.m_aGH[size_t(2 * H + i)]);
				F.m_aR[size_t(i)] = R;
				F.m_aZ[size_t(i)] = Z;
				F.m_aN[size_t(i)] = N;
				F.m_aFeat[size_t(i)] = F.m_aTrunk[size_t(i)] + ((1.0f - Z) * N + Z * pHShort[i]);
			}
		}
		else
		{
			for(int i = 0; i < H; i++)
				F.m_aFeat[size_t(i)] = F.m_aTrunk[size_t(i)];
		}

		F.m_aOut.assign(size_t(Shape.OutSize()), 0.0f);
		int Offset = 0;
		for(int h = 0; h < Shape.m_NumHeads; h++)
		{
			const int N = Shape.m_aHeadSizes[h];
			for(int o = 0; o < N; o++)
			{
				float Sum = P.m_HeadB[h][size_t(o)];
				const float *pRow = P.m_HeadW[h].data() + size_t(o) * H;
				for(int i = 0; i < H; i++)
					Sum += pRow[i] * F.m_aFeat[size_t(i)];
				F.m_aOut[size_t(Offset + o)] = Sum;
			}
			Offset += N;
		}
		{
			float Sum = P.m_ValueB[0];
			for(int i = 0; i < H; i++)
				Sum += P.m_ValueW[size_t(i)] * F.m_aFeat[size_t(i)];
			F.m_aOut[size_t(Offset)] = Sum;
		}
	}

	// ------------------------------------------------------------------
	// Обратный проход. dOut — производные по логитам всех голов и value.
	// Память считается входом (усечённый BPTT), поэтому dHprev не считаем.
	// ------------------------------------------------------------------
	inline void Backward(const SShape &Shape, const SParams &P, const float *pGrid, const float *pScalars,
		const float *pHShort, const float *pHLong, const SForward &F, const float *pDOut, SGrads &G)
	{
		const int H = Shape.m_Hidden;
		const int SH = Shape.m_ScalHidden;
		const int GI = Shape.m_GridInputs;
		const int S = Shape.m_NumScalars;
		const int TI = Shape.TrunkInputs();

		std::vector<float> dFeat(size_t(H), 0.0f);
		int Offset = 0;
		for(int h = 0; h < Shape.m_NumHeads; h++)
		{
			const int N = Shape.m_aHeadSizes[h];
			for(int o = 0; o < N; o++)
			{
				const float d = pDOut[Offset + o];
				if(d == 0.0f)
					continue;
				G.m_G.m_HeadB[h][size_t(o)] += d;
				float *pGradRow = G.m_G.m_HeadW[h].data() + size_t(o) * H;
				const float *pRow = P.m_HeadW[h].data() + size_t(o) * H;
				for(int i = 0; i < H; i++)
				{
					pGradRow[i] += d * F.m_aFeat[size_t(i)];
					dFeat[size_t(i)] += d * pRow[i];
				}
			}
			Offset += N;
		}
		{
			const float d = pDOut[Offset];
			G.m_G.m_ValueB[0] += d;
			for(int i = 0; i < H; i++)
			{
				G.m_G.m_ValueW[size_t(i)] += d * F.m_aFeat[size_t(i)];
				dFeat[size_t(i)] += d * P.m_ValueW[size_t(i)];
			}
		}

		// feat = trunk + gru_out
		std::vector<float> dTrunk(dFeat);
		if(Shape.m_Memory)
		{
			const size_t Gates = size_t(3) * H;
			std::vector<float> dGI(Gates, 0.0f), dGH(Gates, 0.0f);
			for(int i = 0; i < H; i++)
			{
				const float dh = dFeat[size_t(i)];
				const float Z = F.m_aZ[size_t(i)];
				const float N = F.m_aN[size_t(i)];
				const float R = F.m_aR[size_t(i)];
				const float HPrev = pHShort[i];

				const float dNg = dh * (1.0f - Z);
				const float dZg = dh * (HPrev - N);
				const float dZPre = dZg * Z * (1.0f - Z);
				const float dNPre = dNg * (1.0f - N * N);

				dGI[size_t(2 * H + i)] += dNPre;
				dGH[size_t(2 * H + i)] += dNPre * R;
				const float dRPre = dNPre * F.m_aGH[size_t(2 * H + i)] * R * (1.0f - R);
				dGI[size_t(i)] += dRPre;
				dGH[size_t(i)] += dRPre;
				dGI[size_t(H + i)] += dZPre;
				dGH[size_t(H + i)] += dZPre;
			}
			for(size_t g = 0; g < Gates; g++)
			{
				G.m_G.m_GruBIh[g] += dGI[g];
				G.m_G.m_GruBHh[g] += dGH[g];
				float *pGradI = G.m_G.m_GruWIh.data() + g * H;
				float *pGradH = G.m_G.m_GruWHh.data() + g * H;
				const float *pRowI = P.m_GruWIh.data() + g * H;
				const float *pRowH = P.m_GruWHh.data() + g * H;
				for(int i = 0; i < H; i++)
				{
					pGradI[i] += dGI[g] * F.m_aTrunk[size_t(i)];
					pGradH[i] += dGH[g] * pHShort[i];
					dTrunk[size_t(i)] += dGI[g] * pRowI[i];
				}
			}
		}

		std::vector<float> dTrunkIn(size_t(TI), 0.0f);
		for(int o = 0; o < H; o++)
		{
			if(F.m_aTrunk[size_t(o)] <= 0.0f)
				continue;
			const float d = dTrunk[size_t(o)];
			G.m_G.m_TrunkB[size_t(o)] += d;
			float *pGradRow = G.m_G.m_TrunkW.data() + size_t(o) * TI;
			const float *pRow = P.m_TrunkW.data() + size_t(o) * TI;
			for(int i = 0; i < TI; i++)
			{
				pGradRow[i] += d * F.m_aTrunkIn[size_t(i)];
				dTrunkIn[size_t(i)] += d * pRow[i];
			}
		}

		for(int o = 0; o < H; o++)
		{
			if(F.m_aGridHidden[size_t(o)] <= 0.0f)
				continue;
			const float d = dTrunkIn[size_t(o)];
			G.m_G.m_FcGridB[size_t(o)] += d;
			float *pGradRow = G.m_G.m_FcGridW.data() + size_t(o) * GI;
			for(int i = 0; i < GI; i++)
				pGradRow[i] += d * pGrid[i];
		}
		for(int o = 0; o < SH; o++)
		{
			if(F.m_aScalHidden[size_t(o)] <= 0.0f)
				continue;
			const float d = dTrunkIn[size_t(H + o)];
			G.m_G.m_FcScalB[size_t(o)] += d;
			float *pGradRow = G.m_G.m_FcScalW.data() + size_t(o) * S;
			for(int i = 0; i < S; i++)
				pGradRow[i] += d * pScalars[i];
		}
		(void)pHLong;
	}

	// ------------------------------------------------------------------
	// Adam
	// ------------------------------------------------------------------
	class CAdam
	{
	public:
		void Init(const SShape &Shape, float Lr, float Beta1 = 0.9f, float Beta2 = 0.999f, float Eps = 1e-5f)
		{
			m_Lr = Lr;
			m_Beta1 = Beta1;
			m_Beta2 = Beta2;
			m_Eps = Eps;
			m_T = 0;
			std::mt19937 Rng(7);
			m_M.m_G.Init(Shape, Rng);
			m_V.m_G.Init(Shape, Rng);
			m_M.Zero(Shape);
			m_V.Zero(Shape);
		}

		void Step(SParams &P, const SGrads &G, float ClipNorm, float &OutNorm)
		{
			m_T++;
			double SumSq = 0.0;
			for(const auto *p : {&G.m_G.m_FcGridW, &G.m_G.m_FcGridB, &G.m_G.m_FcScalW, &G.m_G.m_FcScalB,
				    &G.m_G.m_TrunkW, &G.m_G.m_TrunkB, &G.m_G.m_GruWIh, &G.m_G.m_GruWHh,
				    &G.m_G.m_GruBIh, &G.m_G.m_GruBHh, &G.m_G.m_ValueW, &G.m_G.m_ValueB})
				for(float x : *p)
					SumSq += double(x) * x;
			for(size_t i = 0; i < G.m_G.m_HeadW.size(); i++)
			{
				for(float x : G.m_G.m_HeadW[i])
					SumSq += double(x) * x;
				for(float x : G.m_G.m_HeadB[i])
					SumSq += double(x) * x;
			}
			const float Norm = float(std::sqrt(SumSq));
			OutNorm = Norm;
			float Scale = 1.0f;
			if(ClipNorm > 0.0f && Norm > ClipNorm)
				Scale = ClipNorm / (Norm + 1e-8f);
			m_Scale = Scale;

			const float C1 = 1.0f - std::pow(m_Beta1, float(m_T));
			const float C2 = 1.0f - std::pow(m_Beta2, float(m_T));
			Apply(P.m_FcGridW, G.m_G.m_FcGridW, m_M.m_G.m_FcGridW, m_V.m_G.m_FcGridW, C1, C2);
			Apply(P.m_FcGridB, G.m_G.m_FcGridB, m_M.m_G.m_FcGridB, m_V.m_G.m_FcGridB, C1, C2);
			Apply(P.m_FcScalW, G.m_G.m_FcScalW, m_M.m_G.m_FcScalW, m_V.m_G.m_FcScalW, C1, C2);
			Apply(P.m_FcScalB, G.m_G.m_FcScalB, m_M.m_G.m_FcScalB, m_V.m_G.m_FcScalB, C1, C2);
			Apply(P.m_TrunkW, G.m_G.m_TrunkW, m_M.m_G.m_TrunkW, m_V.m_G.m_TrunkW, C1, C2);
			Apply(P.m_TrunkB, G.m_G.m_TrunkB, m_M.m_G.m_TrunkB, m_V.m_G.m_TrunkB, C1, C2);
			Apply(P.m_GruWIh, G.m_G.m_GruWIh, m_M.m_G.m_GruWIh, m_V.m_G.m_GruWIh, C1, C2);
			Apply(P.m_GruWHh, G.m_G.m_GruWHh, m_M.m_G.m_GruWHh, m_V.m_G.m_GruWHh, C1, C2);
			Apply(P.m_GruBIh, G.m_G.m_GruBIh, m_M.m_G.m_GruBIh, m_V.m_G.m_GruBIh, C1, C2);
			Apply(P.m_GruBHh, G.m_G.m_GruBHh, m_M.m_G.m_GruBHh, m_V.m_G.m_GruBHh, C1, C2);
			Apply(P.m_ValueW, G.m_G.m_ValueW, m_M.m_G.m_ValueW, m_V.m_G.m_ValueW, C1, C2);
			Apply(P.m_ValueB, G.m_G.m_ValueB, m_M.m_G.m_ValueB, m_V.m_G.m_ValueB, C1, C2);
			for(size_t i = 0; i < P.m_HeadW.size(); i++)
			{
				Apply(P.m_HeadW[i], G.m_G.m_HeadW[i], m_M.m_G.m_HeadW[i], m_V.m_G.m_HeadW[i], C1, C2);
				Apply(P.m_HeadB[i], G.m_G.m_HeadB[i], m_M.m_G.m_HeadB[i], m_V.m_G.m_HeadB[i], C1, C2);
			}
		}

	private:
		void Apply(std::vector<float> &W, const std::vector<float> &G, std::vector<float> &M, std::vector<float> &V, float C1, float C2)
		{
			for(size_t i = 0; i < W.size(); i++)
			{
				const float g = G[i] * m_Scale;
				M[i] = m_Beta1 * M[i] + (1.0f - m_Beta1) * g;
				V[i] = m_Beta2 * V[i] + (1.0f - m_Beta2) * g * g;
				const float Mh = M[i] / C1;
				const float Vh = V[i] / C2;
				W[i] -= m_Lr * Mh / (std::sqrt(Vh) + m_Eps);
			}
		}

		float m_Lr = 2e-4f, m_Beta1 = 0.9f, m_Beta2 = 0.999f, m_Eps = 1e-5f, m_Scale = 1.0f;
		int m_T = 0;
		SGrads m_M, m_V;
	};
}

#endif
