/* Батчевые вычисления для PPO на C++: матричные умножения и полный
   forward/backward сразу по всей пачке наблюдений.

   Зачем: пошаговый расчёт читал матрицу весов (2 МБ) заново на каждый семпл,
   поэтому 12 воркеров давали те же 900 тик/с, что и один. Здесь веса читаются
   один раз на пачку, а плотные слои считаются блочным GEMM с OpenMP.

   Обозначения: X — пачка (B × K), W — веса слоя (N × K), выход C = X @ W^T + b.
*/

#ifndef TRAINING_PPO_BATCH_H
#define TRAINING_PPO_BATCH_H

#include "ppo_core.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace Ppo
{
	// C[i][o] = sum_k X[i][k] * W[o][k] + b[o]
	// Блочный GEMM: пачка режется на блоки по i, выход — по o, чтобы рабочий
	// набор (X-блок и W-блок) оставался в кэше.
	inline void GemmNT(const float *X, int B, int K, const float *W, int N, const float *pBias, float *C, int Threads)
	{
		constexpr int IB = 32; // блок по пачке
		constexpr int OB = 16; // блок по выходам
		const int NumIBlocks = (B + IB - 1) / IB;
		const int NumOBlocks = (N + OB - 1) / OB;
		const int Total = NumIBlocks * NumOBlocks;

#if defined(_OPENMP)
	#pragma omp parallel for num_threads(Threads) schedule(dynamic)
#endif
		for(int Block = 0; Block < Total; Block++)
		{
			const int i0 = (Block / NumOBlocks) * IB;
			const int o0 = (Block % NumOBlocks) * OB;
			const int i1 = std::min(B, i0 + IB);
			const int o1 = std::min(N, o0 + OB);
			for(int i = i0; i < i1; i++)
			{
				const float *pX = X + size_t(i) * K;
				float *pC = C + size_t(i) * N;
				for(int o = o0; o < o1; o++)
				{
					const float *pW = W + size_t(o) * K;
					float Sum = pBias ? pBias[o] : 0.0f;
					// четыре независимые суммы: компилятор векторизует без зависимости по цепочке
					float s0 = 0.0f, s1 = 0.0f, s2 = 0.0f, s3 = 0.0f;
					int k = 0;
					for(; k + 3 < K; k += 4)
					{
						s0 += pW[k] * pX[k];
						s1 += pW[k + 1] * pX[k + 1];
						s2 += pW[k + 2] * pX[k + 2];
						s3 += pW[k + 3] * pX[k + 3];
					}
					for(; k < K; k++)
						s0 += pW[k] * pX[k];
					Sum += (s0 + s1) + (s2 + s3);
					pC[o] = Sum;
				}
			}
		}
	}

	// dX[i][k] += sum_o dC[i][o] * W[o][k]
	inline void GemmTN_dX(const float *dC, int B, int N, const float *W, int K, float *dX, int Threads)
	{
		std::memset(dX, 0, sizeof(float) * size_t(B) * size_t(K));
#if defined(_OPENMP)
	#pragma omp parallel for num_threads(Threads) schedule(static)
#endif
		for(int i = 0; i < B; i++)
		{
			const float *pD = dC + size_t(i) * N;
			float *pOut = dX + size_t(i) * K;
			for(int o = 0; o < N; o++)
			{
				const float d = pD[o];
				if(d == 0.0f)
					continue;
				const float *pW = W + size_t(o) * K;
#if defined(_OPENMP)
#endif
				for(int k = 0; k < K; k++)
					pOut[k] += d * pW[k];
			}
		}
	}

	// dW[o][k] += sum_i dC[i][o] * X[i][k]   (аккумулирует, не обнуляет)
	inline void GemmTN_dW(const float *dC, int B, int N, const float *X, int K, float *dW, int Threads)
	{
		constexpr int OB = 16; // блок выходов: его кусок dW остаётся в кэше
		constexpr int IB = 64; // блок пачки: кусок X тоже
		const int NumO = (N + OB - 1) / OB;
#if defined(_OPENMP)
	#pragma omp parallel for num_threads(Threads) schedule(dynamic)
#endif
		for(int ob = 0; ob < NumO; ob++)
		{
			const int o0 = ob * OB;
			const int o1 = std::min(N, o0 + OB);
			for(int ib = 0; ib < B; ib += IB)
			{
				const int i1 = std::min(B, ib + IB);
				for(int o = o0; o < o1; o++)
				{
					float *pW = dW + size_t(o) * K;
					for(int i = ib; i < i1; i++)
					{
						const float d = dC[size_t(i) * N + o];
						if(d == 0.0f)
							continue;
						const float *pX = X + size_t(i) * K;
						for(int k = 0; k < K; k++)
							pW[k] += d * pX[k];
					}
				}
			}
		}
	}

	// -----------------------------------------------------------------------
	// Рабочие буферы под пачку (переиспользуются между вызовами)
	// -----------------------------------------------------------------------
	struct SBatchWork
	{
		int m_B = 0;
		int m_H = 0;
		std::vector<float> m_aGridHidden, m_aScalHidden, m_aTrunkIn, m_aTrunk, m_aFeat;
		std::vector<float> m_aWOut; // склеенные головы + value: (sum(heads)+1) x H
		std::vector<float> m_aOutBias; // смещения голов + value
		std::vector<float> m_aDOut, m_aDFeat, m_aDTrunk, m_aDTrunkIn;
		std::vector<float> m_aDGridHidden, m_aDScalHidden;
		std::vector<float> m_aGR, m_aGZ, m_aGN, m_aGHn; // для обратного прохода памяти

		void Ensure(int B, int H, int HeadTotal)
		{
			if(m_B == B && m_H == H)
				return;
			m_B = B;
			m_H = H;
			m_aGridHidden.assign(size_t(B) * H, 0.0f);
			m_aScalHidden.assign(size_t(B) * 64, 0.0f);
			m_aTrunkIn.assign(size_t(B) * (H + 64 + H), 0.0f);
			m_aTrunk.assign(size_t(B) * H, 0.0f);
			m_aFeat.assign(size_t(B) * H, 0.0f);
			m_aWOut.assign(size_t(HeadTotal) * H, 0.0f);
			m_aOutBias.assign(size_t(HeadTotal), 0.0f);
			m_aDOut.assign(size_t(B) * HeadTotal, 0.0f);
			m_aDFeat.assign(size_t(B) * H, 0.0f);
			m_aDTrunk.assign(size_t(B) * H, 0.0f);
			m_aDTrunkIn.assign(size_t(B) * (H + 64 + H), 0.0f);
			m_aDGridHidden.assign(size_t(B) * H, 0.0f);
			m_aDScalHidden.assign(size_t(B) * 64, 0.0f);
			m_aGR.assign(size_t(B) * H, 0.0f);
			m_aGZ.assign(size_t(B) * H, 0.0f);
			m_aGN.assign(size_t(B) * H, 0.0f);
			m_aGHn.assign(size_t(B) * H, 0.0f);
		}
	};

	// Склейка голов и value в одну матрицу (по строкам) + транспонирование
	// в (H x Total) для GEMM по выходу.
	inline void BuildOutMatrix(const SShape &Shape, const SParams &P, SBatchWork &Work, int Threads)
	{
		const int H = Shape.m_Hidden;
		const int Total = Shape.OutSize();
		Work.m_aWOut.assign(size_t(Total) * size_t(H), 0.0f);
		Work.m_aOutBias.assign(size_t(Total), 0.0f);
		int Offset = 0;
		for(int h = 0; h < Shape.m_NumHeads; h++)
		{
			const int N = Shape.m_aHeadSizes[h];
			for(int o = 0; o < N; o++)
			{
				for(int i = 0; i < H; i++)
					Work.m_aWOut[size_t(Offset + o) * size_t(H) + size_t(i)] = P.m_HeadW[size_t(h)][size_t(o) * H + i];
				Work.m_aOutBias[size_t(Offset + o)] = P.m_HeadB[size_t(h)][size_t(o)];
			}
			Offset += N;
		}
		for(int i = 0; i < H; i++)
			Work.m_aWOut[size_t(Offset) * size_t(H) + size_t(i)] = P.m_ValueW[size_t(i)];
		Work.m_aOutBias[size_t(Offset)] = P.m_ValueB[0];
		(void)Threads;
	}

	// Прямой проход по пачке. Возвращает в out (B x total) логиты и value,
	// а в hNew (B x H) — новое краткосрочное состояние (для обновления памяти).
	inline void ForwardBatch(const SShape &Shape, const SParams &P, SBatchWork &Work, int B,
		const float *pGrid, const float *pScal, const float *pHShort, const float *pHLong,
		float *pOut, float *pHNew, int Threads)
	{

		const int H = Shape.m_Hidden;
		const int GI = Shape.m_GridInputs;
		const int S = Shape.m_NumScalars;
		const int TI = Shape.TrunkInputs();
		const int Total = Shape.OutSize();

		GemmNT(pGrid, B, GI, P.m_FcGridW.data(), H, P.m_FcGridB.data(), Work.m_aGridHidden.data(), Threads);
		for(size_t i = 0; i < Work.m_aGridHidden.size(); i++)
			Work.m_aGridHidden[i] = std::max(0.0f, Work.m_aGridHidden[i]);

		GemmNT(pScal, B, S, P.m_FcScalW.data(), 64, P.m_FcScalB.data(), Work.m_aScalHidden.data(), Threads);
		for(size_t i = 0; i < Work.m_aScalHidden.size(); i++)
			Work.m_aScalHidden[i] = std::max(0.0f, Work.m_aScalHidden[i]);

		for(int b = 0; b < B; b++)
		{
			float *pDst = &Work.m_aTrunkIn[size_t(b) * TI];
			std::memcpy(pDst, &Work.m_aGridHidden[size_t(b) * H], sizeof(float) * size_t(H));
			std::memcpy(pDst + H, &Work.m_aScalHidden[size_t(b) * 64], sizeof(float) * 64);
			if(Shape.m_Memory)
				std::memcpy(pDst + H + 64, pHLong + size_t(b) * H, sizeof(float) * size_t(H));
		}

		GemmNT(Work.m_aTrunkIn.data(), B, TI, P.m_TrunkW.data(), H, P.m_TrunkB.data(), Work.m_aTrunk.data(), Threads);
		for(size_t i = 0; i < Work.m_aTrunk.size(); i++)
			Work.m_aTrunk[i] = std::max(0.0f, Work.m_aTrunk[i]);

		// Память: GRU по семплам (дёшево: 128x128 против 3844x128).
		if(Shape.m_Memory)
		{
			const int Gates = 3 * H;
			std::vector<float> aGI, aGH;
		aGI.resize(size_t(Gates));
		aGH.resize(size_t(Gates));
			for(int b = 0; b < B; b++)
			{
				const float *pT = &Work.m_aTrunk[size_t(b) * H];
				const float *pPrev = pHShort + size_t(b) * H;
				for(int g = 0; g < Gates; g++)
				{
					float SumI = P.m_GruBIh[size_t(g)];
					const float *pRowI = P.m_GruWIh.data() + size_t(g) * H;
					float SumH = P.m_GruBHh[size_t(g)];
					const float *pRowH = P.m_GruWHh.data() + size_t(g) * H;
					for(int i = 0; i < H; i++)
					{
						SumI += pRowI[i] * pT[i];
						SumH += pRowH[i] * pPrev[i];
					}
					aGI[size_t(g)] = SumI;
					aGH[size_t(g)] = SumH;
				}
				for(int i = 0; i < H; i++)
				{
					const float R = Sigmoid(aGI[size_t(i)] + aGH[size_t(i)]);
					const float Z = Sigmoid(aGI[size_t(H + i)] + aGH[size_t(H + i)]);
					const float N = std::tanh(aGI[size_t(2 * H + i)] + R * aGH[size_t(2 * H + i)]);
					const float NewH = (1.0f - Z) * N + Z * pPrev[i];
					Work.m_aGR[size_t(b) * H + i] = R;
					Work.m_aGZ[size_t(b) * H + i] = Z;
					Work.m_aGN[size_t(b) * H + i] = N;
					Work.m_aGHn[size_t(b) * H + i] = aGH[size_t(2 * H + i)];
					Work.m_aFeat[size_t(b) * H + i] = pT[i] + NewH;
					if(pHNew)
						pHNew[size_t(b) * H + i] = NewH;
				}
			}
		}
		else
		{
			Work.m_aFeat = Work.m_aTrunk;
			if(pHNew)
				std::memset(pHNew, 0, sizeof(float) * size_t(B) * size_t(H));
		}

		// головы + value одним GEMM
		std::vector<float> &vW = Work.m_aWOut;
		GemmNT(Work.m_aFeat.data(), B, H, vW.data(), Total, Work.m_aOutBias.data(), pOut, Threads);
		(void)Total;
	}

	// -----------------------------------------------------------------------
	// Обратный проход по пачке: аккумулирует градиенты в G.
	// dOut — (B x Total), где Total = sum(heads) + 1 (value).
	// -----------------------------------------------------------------------
	inline void BackwardBatch(const SShape &Shape, const SParams &P, SBatchWork &Work,
		int B, const float *pGrid, const float *pScal, const float *pHShort,
		const float *pDOut, SGrads &G, int Threads)
	{
		const int H = Shape.m_Hidden;
		const int GI = Shape.m_GridInputs;
		const int S = Shape.m_NumScalars;
		const int TI = Shape.TrunkInputs();
		const int Total = Shape.OutSize();
		const int Gates = 3 * H;

		GemmTN_dX(pDOut, B, Total, Work.m_aWOut.data(), H, Work.m_aDFeat.data(), Threads);
		{
			std::vector<float> aWOutGrad(size_t(Total) * H, 0.0f);
			GemmTN_dW(pDOut, B, Total, Work.m_aFeat.data(), H, aWOutGrad.data(), Threads);
			int Offset = 0;
			for(int h = 0; h < Shape.m_NumHeads; h++)
			{
				const int N = Shape.m_aHeadSizes[h];
				for(int o = 0; o < N; o++)
					for(int i = 0; i < H; i++)
						G.m_G.m_HeadW[size_t(h)][size_t(o) * H + i] += aWOutGrad[size_t(Offset + o) * H + i];
				Offset += N;
			}
			for(int i = 0; i < H; i++)
				G.m_G.m_ValueW[size_t(i)] += aWOutGrad[size_t(Offset) * H + i];
			for(int o = 0; o < Total; o++)
			{
				float Sum = 0.0f;
				for(int b = 0; b < B; b++)
					Sum += pDOut[size_t(b) * Total + o];
				int Off2 = 0;
				bool Done = false;
				for(int h = 0; h < Shape.m_NumHeads && !Done; h++)
				{
					const int N = Shape.m_aHeadSizes[h];
					if(o >= Off2 && o < Off2 + N)
					{
						G.m_G.m_HeadB[size_t(h)][size_t(o - Off2)] += Sum;
						Done = true;
					}
					Off2 += N;
				}
				if(!Done)
					G.m_G.m_ValueB[0] += Sum;
			}
		}

		std::vector<float> aDGI(size_t(B) * size_t(Gates), 0.0f), aDGH(size_t(B) * size_t(Gates), 0.0f);
		for(int b = 0; b < B; b++)
		{
			const float *pDFeat = &Work.m_aDFeat[size_t(b) * H];
			float *pDTrunk = &Work.m_aDTrunk[size_t(b) * H];
			std::memcpy(pDTrunk, pDFeat, sizeof(float) * size_t(H));
			if(!Shape.m_Memory)
				continue;
			const float *pHS = pHShort + size_t(b) * H;
			const float *pR = &Work.m_aGR[size_t(b) * H];
			const float *pZ = &Work.m_aGZ[size_t(b) * H];
			const float *pN = &Work.m_aGN[size_t(b) * H];
			const float *pGHn = &Work.m_aGHn[size_t(b) * H];
			float *pDGI = &aDGI[size_t(b) * size_t(Gates)];
			float *pDGH = &aDGH[size_t(b) * size_t(Gates)];
			for(int i = 0; i < H; i++)
			{
				const float dh = pDFeat[i];
				const float Z = pZ[i], N = pN[i], R = pR[i];
				const float dNg = dh * (1.0f - Z);
				const float dZg = dh * (pHS[i] - N);
				const float dZPre = dZg * Z * (1.0f - Z);
				const float dNPre = dNg * (1.0f - N * N);
				pDGI[2 * H + i] += dNPre;
				pDGH[2 * H + i] += dNPre * R;
				const float dRPre = dNPre * pGHn[i] * R * (1.0f - R);
				pDGI[i] += dRPre;
				pDGH[i] += dRPre;
				pDGI[H + i] += dZPre;
				pDGH[H + i] += dZPre;
			}
		}

		if(Shape.m_Memory)
		{
			GemmTN_dW(aDGI.data(), B, Gates, Work.m_aTrunk.data(), H, G.m_G.m_GruWIh.data(), Threads);
			GemmTN_dW(aDGH.data(), B, Gates, pHShort, H, G.m_G.m_GruWHh.data(), Threads);
			for(int g = 0; g < Gates; g++)
			{
				float SumI = 0.0f, SumH = 0.0f;
				for(int b = 0; b < B; b++)
				{
					SumI += aDGI[size_t(b) * size_t(Gates) + size_t(g)];
					SumH += aDGH[size_t(b) * size_t(Gates) + size_t(g)];
				}
				G.m_G.m_GruBIh[size_t(g)] += SumI;
				G.m_G.m_GruBHh[size_t(g)] += SumH;
			}
			std::vector<float> aDTmp(size_t(B) * size_t(H), 0.0f);
			GemmTN_dX(aDGI.data(), B, Gates, P.m_GruWIh.data(), H, aDTmp.data(), Threads);
			for(size_t i = 0; i < aDTmp.size(); i++)
				Work.m_aDTrunk[i] += aDTmp[i];
		}

		for(int b = 0; b < B; b++)
			for(int i = 0; i < H; i++)
				if(Work.m_aTrunk[size_t(b) * H + i] <= 0.0f)
					Work.m_aDTrunk[size_t(b) * H + i] = 0.0f;

		GemmTN_dX(Work.m_aDTrunk.data(), B, H, P.m_TrunkW.data(), TI, Work.m_aDTrunkIn.data(), Threads);
		GemmTN_dW(Work.m_aDTrunk.data(), B, H, Work.m_aTrunkIn.data(), TI, G.m_G.m_TrunkW.data(), Threads);
		for(int o = 0; o < H; o++)
		{
			float Sum = 0.0f;
			for(int b = 0; b < B; b++)
				Sum += Work.m_aDTrunk[size_t(b) * H + o];
			G.m_G.m_TrunkB[size_t(o)] += Sum;
		}

		for(int b = 0; b < B; b++)
		{
			std::memcpy(&Work.m_aDGridHidden[size_t(b) * H], &Work.m_aDTrunkIn[size_t(b) * TI], sizeof(float) * size_t(H));
			std::memcpy(&Work.m_aDScalHidden[size_t(b) * 64], &Work.m_aDTrunkIn[size_t(b) * TI + H], sizeof(float) * 64);
		}
		for(int b = 0; b < B; b++)
			for(int i = 0; i < H; i++)
				if(Work.m_aGridHidden[size_t(b) * H + i] <= 0.0f)
					Work.m_aDGridHidden[size_t(b) * H + i] = 0.0f;
		for(int b = 0; b < B; b++)
			for(int i = 0; i < 64; i++)
				if(Work.m_aScalHidden[size_t(b) * 64 + i] <= 0.0f)
					Work.m_aDScalHidden[size_t(b) * 64 + i] = 0.0f;

		GemmTN_dW(Work.m_aDGridHidden.data(), B, H, pGrid, GI, G.m_G.m_FcGridW.data(), Threads);
		GemmTN_dW(Work.m_aDScalHidden.data(), B, 64, pScal, S, G.m_G.m_FcScalW.data(), Threads);
		for(int o = 0; o < H; o++)
		{
			float Sum = 0.0f;
			for(int b = 0; b < B; b++)
				Sum += Work.m_aDGridHidden[size_t(b) * H + o];
			G.m_G.m_FcGridB[size_t(o)] += Sum;
		}
		for(int o = 0; o < 64; o++)
		{
			float Sum = 0.0f;
			for(int b = 0; b < B; b++)
				Sum += Work.m_aDScalHidden[size_t(b) * 64 + o];
			G.m_G.m_FcScalB[size_t(o)] += Sum;
		}
	}

}

#endif
