/*
 * SPDX-License-Identifier: LicenseRef-CSSL-1.0
 */

/*!
 * \brief Layered (row-serial) normalized min-sum LDPC decoder for aarch64 NEON.
 *
 * Why: the flooding decoder makes ~10 passes per iteration over edge-sized buffers
 * (cnProc, cn2bn, bnProcPc, bnProc, bn2cn, cnProcPc), 55 KB each at BG1 rate 2/3.
 * On a Cortex-A72 (32 KB L1D) that is memory bound: rate 2/3 decoded at 678 us/CB.
 * Here the posterior LLRs L (<= 68 x 384 int8) stay hot, each check-node message
 * R is read and written once per iteration, and layered scheduling needs roughly
 * half the iterations of flooding.
 *
 * H comes from the flooding LUTs that nrLDPC_init() already selected for BG/Z/rate:
 * row i of CN group g, BN slot j -> column posBnInCnProcBuf[g][j][i], shift
 * circShift[g][j][i]; check node n of that row reads L[col][(n + shift) % Z].
 *
 * The posteriors are saturating int8. Once one saturates, L - R no longer gives back the sum without R and the
 * decoder can stay trapped, mostly on the punctured columns (up to ~30 rows) at low code rate. Capping |R| and
 * scaling the input LLRs down to a mean magnitude prevents that.
 */

#ifndef __NR_LDPC_LAYERED_NEON__H__
#define __NR_LDPC_LAYERED_NEON__H__

#if defined(__aarch64__)
#include <arm_neon.h>
#include <stdlib.h>
#include <string.h>

#define NR_LDPC_LAYERED_MAX_EDGES 316 // BG1 R13
#define NR_LDPC_LAYERED_MAX_ROWS 46
#define NR_LDPC_LAYERED_MAX_DEG 19
#define NR_LDPC_LAYERED_MAX_COLS 68
/* Cap of |R|. ldpctest over all code rates and SNRs: no error where int16 posteriors have none; from 48 on, blocks fail
 * at rates <= 1/2, and lower caps need more iterations. */
#define NR_LDPC_LAYERED_MAX_MSG 40

typedef struct {
  int nRows;
  uint16_t rowStart[NR_LDPC_LAYERED_MAX_ROWS + 1];
  uint8_t col[NR_LDPC_LAYERED_MAX_EDGES];
  uint16_t shift[NR_LDPC_LAYERED_MAX_EDGES];
} nrLDPC_layered_graph_t;

static inline void nrLDPC_layered_graph(const t_nrLDPC_lut *lut, int BG, nrLDPC_layered_graph_t *g)
{
  static const uint8_t deg1[NR_LDPC_NUM_CN_GROUPS_BG1] = {3, 4, 5, 6, 7, 8, 9, 10, 19};
  static const uint8_t deg2[NR_LDPC_NUM_CN_GROUPS_BG2] = {3, 4, 5, 6, 8, 10};
  const uint8_t *deg = BG == 1 ? deg1 : deg2;
  const int nGroups = BG == 1 ? NR_LDPC_NUM_CN_GROUPS_BG1 : NR_LDPC_NUM_CN_GROUPS_BG2;
  int e = 0, r = 0;
  // high-degree (core) rows first: they carry the punctured columns
  for (int grp = nGroups - 1; grp >= 0; grp--) {
    for (int i = 0; i < lut->numCnInCnGroups[grp]; i++) {
      g->rowStart[r++] = e;
      for (int j = 0; j < deg[grp]; j++) {
        g->col[e] = (arrPos(lut->posBnInCnProcBuf[grp], j))[i];
        g->shift[e] = (arrPos(lut->circShift[grp], j))[i];
        e++;
      }
    }
  }
  g->rowStart[r] = e;
  g->nRows = r;
}

/* Drop the rows whose degree-1 (extension parity) column was not received: its LLRs are
 * all zero, so the row's min is 0 and it sends 0 to every other column, every iteration.
 * Exact, and at code rate ~0.5 it removes more than half of the R13 graph's 46 rows. */
static inline void nrLDPC_layered_prune(nrLDPC_layered_graph_t *g, const int8_t *llr, uint32_t numLLR, int Z)
{
  uint8_t deg[NR_LDPC_LAYERED_MAX_COLS] = {0};
  for (int e = 0; e < g->rowStart[g->nRows]; e++)
    deg[g->col[e]]++;
  int e = 0, r = 0;
  for (int i = 0; i < g->nRows; i++) {
    const int e0 = g->rowStart[i], e1 = g->rowStart[i + 1];
    bool dead = false;
    for (int j = e0; j < e1 && !dead; j++) {
      const int c = g->col[j];
      if (deg[c] != 1)
        continue;
      const uint32_t k0 = c * Z, k1 = k0 + Z < numLLR ? k0 + Z : numLLR;
      uint8x16_t nz = vdupq_n_u8(0);
      uint32_t k = k0;
      for (; k + 16 <= k1; k += 16)
        nz = vorrq_u8(nz, vreinterpretq_u8_s8(vld1q_s8(llr + k)));
      uint8_t any = vmaxvq_u8(nz);
      for (; k < k1; k++)
        any |= llr[k];
      dead = !any;
    }
    if (dead)
      continue;
    g->rowStart[r++] = e;
    for (int j = e0; j < e1; j++, e++) {
      g->col[e] = g->col[j];
      g->shift[e] = g->shift[j];
    }
  }
  g->rowStart[r] = e;
  g->nRows = r;
}

/* One layered iteration over all rows. Returns true when every row's parity held on
 * the LLRs it read (on-the-fly syndrome; the CRC or the caller's checks guard it). */
static inline bool nrLDPC_layered_iter(const nrLDPC_layered_graph_t *g, int8_t *L, int8_t *R, int8_t *T, int Z, int Zp)
{
  bool synd_ok = true;
  const uint8x16_t maxLLR = vdupq_n_u8(127), maxMsg = vdupq_n_u8(NR_LDPC_LAYERED_MAX_MSG);
  for (int r = 0; r < g->nRows; r++) {
    const int e0 = g->rowStart[r], d = g->rowStart[r + 1] - e0;
    int8_t *Rr = R + e0 * Zp;
    for (int j = 0; j < d; j++) {
      const int8_t *Lc = L + g->col[e0 + j] * Z;
      const int s = g->shift[e0 + j];
      int8_t *Tj = T + j * Zp;
      memcpy(Tj, Lc + s, Z - s);
      memcpy(Tj + Z - s, Lc, s);
      if (Zp != Z)
        memset(Tj + Z, 0, Zp - Z);
    }
    uint8x16_t parity_fail = vdupq_n_u8(0);
    for (int n = 0; n < Zp; n += 16) {
      uint8x16_t min1 = maxLLR, min2 = maxLLR;
      int8x16_t sx = vdupq_n_s8(0), px = vdupq_n_s8(0);
      for (int j = 0; j < d; j++) {
        int8_t *Tj = T + j * Zp + n;
        const int8x16_t l = vld1q_s8(Tj);
        px = veorq_s8(px, l);
        const int8x16_t t = vqsubq_s8(l, vld1q_s8(Rr + j * Zp + n));
        vst1q_s8(Tj, t);
        sx = veorq_s8(sx, t);
        const uint8x16_t at = vreinterpretq_u8_s8(vqabsq_s8(t));
        min2 = vminq_u8(min2, vmaxq_u8(min1, at));
        min1 = vminq_u8(min1, at);
      }
      parity_fail = vorrq_u8(parity_fail, vcltzq_s8(px));
      // normalized min-sum: x3/4, capped
      const uint8x16_t m1 = vminq_u8(vsubq_u8(min1, vshrq_n_u8(min1, 2)), maxMsg);
      const uint8x16_t m2 = vminq_u8(vsubq_u8(min2, vshrq_n_u8(min2, 2)), maxMsg);
      for (int j = 0; j < d; j++) {
        int8_t *Tj = T + j * Zp + n;
        const int8x16_t t = vld1q_s8(Tj);
        const uint8x16_t at = vreinterpretq_u8_s8(vqabsq_s8(t));
        const int8x16_t mag = vreinterpretq_s8_u8(vbslq_u8(vceqq_u8(at, min1), m2, m1));
        const int8x16_t sgn = vreinterpretq_s8_u8(vcltzq_s8(veorq_s8(sx, t)));
        const int8x16_t rn = vsubq_s8(veorq_s8(mag, sgn), sgn);
        vst1q_s8(Rr + j * Zp + n, rn);
        vst1q_s8(Tj, vqaddq_s8(t, rn));
      }
    }
    if (vmaxvq_u8(parity_fail))
      synd_ok = false;
    for (int j = 0; j < d; j++) {
      int8_t *Lc = L + g->col[e0 + j] * Z;
      const int s = g->shift[e0 + j];
      const int8_t *Tj = T + j * Zp;
      memcpy(Lc + s, Tj, Z - s);
      memcpy(Lc, Tj + Z - s, s);
    }
  }
  return synd_ok;
}

/* Hard decision / LLR output in column order, as the flooding decoder produces it. */
static inline void nrLDPC_layered_output(uint8_t *p_out, int8_t *L, uint32_t numLLR, e_nrLDPC_outMode outMode)
{
  if (outMode == nrLDPC_outMode_LLRINT8)
    memcpy(p_out, L, numLLR);
  else if (outMode == nrLDPC_outMode_BIT)
    nrLDPC_llr2bitPacked(p_out, L, numLLR);
  else
    nrLDPC_llr2bit(p_out, L, numLLR);
}

/* Largest mean |LLR| after the input scaling, chosen by BLER over 1, 2 and 4 layers. Graphs with >= 40 active rows (code
 * rate below ~0.35) sum up more messages per posterior and need more headroom. */
#define NR_LDPC_LAYERED_MEAN_TARGET 22
#define NR_LDPC_LAYERED_MEAN_TARGET_LOW_RATE 14

/* Copy the LLRs to L, scaled down to the target mean magnitude to give the int8 posteriors headroom. The LLR scale depends
 * on the detector and the layer count as much as on the modulation, so it is measured on the received (non-zero) LLRs. */
static inline void nrLDPC_layered_input(int8_t *L, const int8_t *llr, uint32_t numLLR, uint32_t target)
{
  uint32x4_t acc = vdupq_n_u32(0), cnt = vdupq_n_u32(0);
  uint32_t i = 0;
  for (; i + 16 <= numLLR; i += 16) {
    const int8x16_t x = vld1q_s8(llr + i);
    acc = vpadalq_u16(acc, vpaddlq_u8(vreinterpretq_u8_s8(vqabsq_s8(x))));
    cnt = vpadalq_u16(cnt, vpaddlq_u8(vshrq_n_u8(vtstq_s8(x, x), 7)));
  }
  uint32_t sum = vaddvq_u32(acc), n = vaddvq_u32(cnt);
  for (; i < numLLR; i++) {
    sum += abs(llr[i]);
    n += llr[i] != 0;
  }
  if (sum <= target * n) {
    memcpy(L, llr, numLLR);
    return;
  }
  const int f = 256 * target * n / sum; // <= 255: x * f fits in int16
  for (i = 0; i + 16 <= numLLR; i += 16) {
    const int8x16_t x = vld1q_s8(llr + i);
    const int16x8_t lo = vmulq_n_s16(vmovl_s8(vget_low_s8(x)), f);
    const int16x8_t hi = vmulq_n_s16(vmovl_high_s8(x), f);
    vst1q_s8(L + i, vrshrn_high_n_s16(vrshrn_n_s16(lo, 8), hi, 8));
  }
  for (; i < numLLR; i++)
    L[i] = (llr[i] * f + 128) >> 8;
}

static inline uint32_t nrLDPC_decoder_layered(const int8_t *p_llr,
                                              uint8_t *p_out,
                                              uint32_t numLLR,
                                              const t_nrLDPC_lut *p_lut,
                                              t_nrLDPC_dec_params *p_decParams,
                                              t_nrLDPC_time_stats *p_profiler,
                                              decode_abort_t *ab)
{
  nrLDPC_layered_graph_t g;
  nrLDPC_layered_graph(p_lut, p_decParams->BG, &g);
  nrLDPC_layered_prune(&g, p_llr, numLLR, p_decParams->Z);
  const int Z = p_decParams->Z, Zp = (Z + 15) & ~15;
  const int numMaxIter = p_decParams->numMaxIter;
  int8_t L[NR_LDPC_LAYERED_MAX_COLS * NR_LDPC_ZMAX] __attribute__((aligned(64)));
  int8_t R[NR_LDPC_LAYERED_MAX_EDGES * NR_LDPC_ZMAX] __attribute__((aligned(64)));
  int8_t T[NR_LDPC_LAYERED_MAX_DEG * NR_LDPC_ZMAX] __attribute__((aligned(64)));

  NR_LDPC_PROFILER_DETAIL(p_profiler, start_meas(&p_profiler->llr2llrProcBuf));
  memset(R, 0, g.rowStart[g.nRows] * Zp);
  const uint32_t target = g.nRows >= 40 ? NR_LDPC_LAYERED_MEAN_TARGET_LOW_RATE : NR_LDPC_LAYERED_MEAN_TARGET;
  nrLDPC_layered_input(L, p_llr, numLLR, target);
  NR_LDPC_PROFILER_DETAIL(p_profiler, stop_meas(&p_profiler->llr2llrProcBuf));

  int it = 0;
  bool done = false;
  for (; it < numMaxIter; it++) {
    if (check_abort(ab))
      return numMaxIter;
    NR_LDPC_PROFILER_DETAIL(p_profiler, start_meas(&p_profiler->cnProc));
    const bool synd_ok = nrLDPC_layered_iter(&g, L, R, T, Z, Zp);
    NR_LDPC_PROFILER_DETAIL(p_profiler, stop_meas(&p_profiler->cnProc));
    if (p_decParams->check_crc) {
      NR_LDPC_PROFILER_DETAIL(p_profiler, start_meas(&p_profiler->llr2bit));
      nrLDPC_layered_output(p_out, L, numLLR, p_decParams->outMode);
      NR_LDPC_PROFILER_DETAIL(p_profiler, stop_meas(&p_profiler->llr2bit));
      if (p_decParams->check_crc(p_out, p_decParams->Kprime, p_decParams->crc_type)) {
        done = true;
        break;
      }
    } else if (synd_ok) {
      done = true;
      break;
    }
  }
  if (!p_decParams->check_crc) {
    NR_LDPC_PROFILER_DETAIL(p_profiler, start_meas(&p_profiler->llr2bit));
    nrLDPC_layered_output(p_out, L, numLLR, p_decParams->outMode);
    NR_LDPC_PROFILER_DETAIL(p_profiler, stop_meas(&p_profiler->llr2bit));
  }
  if (!done)
    return numMaxIter;
  // iterations used; callers treat >= numMaxIter as failure, so a success on the
  // last allowed iteration reports numMaxIter - 1
  return it + 1 < numMaxIter ? it + 1 : numMaxIter - 1;
}

#endif /* __aarch64__ */
#endif
