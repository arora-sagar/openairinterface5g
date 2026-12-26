/*
 * SPDX-License-Identifier: LicenseRef-CSSL-1.0
 */

/*! \file PHY/CODING/nrLDPC_coding/nrLDPC_coding_segment/nrLDPC_coding_segment_encoder.c
 * \brief Top-level routines for implementing LDPC encoding of transport channels
 */

#include "nr_rate_matching.h"
#include "PHY/CODING/coding_extern.h"
#include "PHY/CODING/coding_defs.h"
#include "PHY/CODING/nrLDPC_coding/nrLDPC_coding_interface.h"
#include "PHY/CODING/nrLDPC_extern.h"
#include "common/utils/LOG/log.h"
#include "common/utils/nr/nr_common.h"
#include <openair2/UTIL/OPT/opt.h>

#include <syscall.h>
#include <stdatomic.h>

#define DEBUG_LDPC_ENCODING
//#define DEBUG_LDPC_ENCODING_FREE 1

/**
 * \brief write nrLDPC_coding_segment_encoder output with interleaver output
 * the interleaver output has 8 bits from 8 different segments per byte
 * nrLDPC_coding_segment_encoder is made of concatenated packed segments
 * \param f input interleaved segment, 8 bits from 8 segments per byte
 * \param E number of bits per segment in f
 * \param f2 input interleaved segment, 8 bits from 8 segments per byte
 * interleaved with E2 if there was a E shift in the segment group
 * \param E2 number of bits per segment in f2
 * \param E2_first_segment index of the first segment of size E2 if there is a E shift in the segment group
 * \param nb_segments number of segments in the group
 * \param output nrLDPC_coding_segment_encoder with concatenated segments and packed bits
 * \param Eoffset offset in number of bits of the first segment of the segment group within output
 */
#if !defined(__aarch64__)
static void write_task_output(uint8_t *f,
                              uint32_t E,
                              uint8_t *f2,
                              uint32_t E2,
                              uint32_t E2_first_segment,
                              uint32_t nb_segments,
                              uint8_t *output,
                              uint32_t Eoffset)
{

#if defined(__AVX512VBMI__)
  uint64_t *output_p = (uint64_t*)output;
  __m512i inc = _mm512_set1_epi8(0x1);

  for (int i=0;i<E2;i+=64) {
    uint32_t Eoffset2 = Eoffset;
    __m512i bitperm = _mm512_set1_epi64(0x3830282018100800);
    if (i<E) {
      for (int j=0; j < E2_first_segment; j++) {
        // Note: Here and below for AVX2, we are using the 64-bit SIMD instruction
        // instead of C >>/<< because when the Eoffset2_bit is 64 or 0, the <<
        // and >> operations are undefined and in fact don't give "0" which is
        // what we want here. The SIMD version do give 0 when the shift is 64
        uint32_t Eoffset2_byte = Eoffset2 >> 6;
        uint32_t Eoffset2_bit = Eoffset2 & 63;
        __m64 tmp = (__m64)_mm512_bitshuffle_epi64_mask(((__m512i *)f)[i >> 6],bitperm);
        *(__m64*)(output_p + Eoffset2_byte)   = _mm_or_si64(*(__m64*)(output_p + Eoffset2_byte),_mm_slli_si64(tmp,Eoffset2_bit));
        *(__m64*)(output_p + Eoffset2_byte+1) = _mm_or_si64(*(__m64*)(output_p + Eoffset2_byte+1),_mm_srli_si64(tmp,(64-Eoffset2_bit)));
        Eoffset2 += E;
        bitperm = _mm512_add_epi8(bitperm ,inc);
      }
    } else {
      for (int j=0; j < E2_first_segment; j++) {
        Eoffset2 += E;
        bitperm = _mm512_add_epi8(bitperm ,inc);
      }
    }
    for (int j=E2_first_segment; j < nb_segments; j++) {
      uint32_t Eoffset2_byte = Eoffset2 >> 6;
      uint32_t Eoffset2_bit = Eoffset2 & 63;
      __m64 tmp = (__m64)_mm512_bitshuffle_epi64_mask(((__m512i *)f2)[i >> 6],bitperm);
      *(__m64*)(output_p + Eoffset2_byte)   = _mm_or_si64(*(__m64*)(output_p + Eoffset2_byte),_mm_slli_si64(tmp,Eoffset2_bit));
      *(__m64*)(output_p + Eoffset2_byte+1) = _mm_or_si64(*(__m64*)(output_p + Eoffset2_byte+1),_mm_srli_si64(tmp,(64-Eoffset2_bit)));
      Eoffset2 += E2;
      bitperm = _mm512_add_epi8(bitperm ,inc);
    }
    output_p++;
  }

#else
  uint32_t *output_p = (uint32_t*)output;

  for (int i=0; i < E2; i += 32) {
    uint32_t Eoffset2 = Eoffset;
    if (i < E) {
      for (int j = 0; j < E2_first_segment; j++) {
        // Note: Here and below, we are using the 64-bit SIMD instruction
        // instead of C >>/<< because when the Eoffset2_bit is 64 or 0, the <<
        // and >> operations are undefined and in fact don't give "0" which is
        // what we want here. The SIMD version do give 0 when the shift is 64
        uint32_t Eoffset2_byte = Eoffset2 >> 5;
        uint32_t Eoffset2_bit = Eoffset2 & 31;
        int tmp = _mm256_movemask_epi8(_mm256_slli_epi16(((__m256i *)f)[i >> 5], 7 - j));
        __m64 tmp64 = _mm_set1_pi32(tmp);
        __m64 out64 = _mm_set_pi32(*(output_p + Eoffset2_byte + 1), *(output_p + Eoffset2_byte));
        __m64 tmp64b = _mm_or_si64(out64, _mm_slli_pi32(tmp64, Eoffset2_bit));
        __m64 tmp64c = _mm_or_si64(out64, _mm_srli_pi32(tmp64, (32 - Eoffset2_bit)));
        *(output_p + Eoffset2_byte) = _m_to_int(tmp64b);
        *(output_p + Eoffset2_byte + 1) = _m_to_int(_mm_srli_si64(tmp64c, 32));
        Eoffset2 += E;
      }
    } else {
      for (int j = 0; j < E2_first_segment; j++) {
        Eoffset2 += E;
      }
    } 
    for (int j = E2_first_segment; j < nb_segments; j++) {
      uint32_t Eoffset2_byte = Eoffset2 >> 5;
      uint32_t Eoffset2_bit = Eoffset2 & 31;
      int tmp = _mm256_movemask_epi8(_mm256_slli_epi16(((__m256i *)f2)[i >> 5], 7 - j));
      __m64 tmp64 = _mm_set1_pi32(tmp);
      __m64 out64 = _mm_set_pi32(*(output_p + Eoffset2_byte + 1), *(output_p + Eoffset2_byte));
      __m64 tmp64b = _mm_or_si64(out64, _mm_slli_pi32(tmp64, Eoffset2_bit));
      __m64 tmp64c = _mm_or_si64(out64, _mm_srli_pi32(tmp64, (32 - Eoffset2_bit)));
      *(output_p + Eoffset2_byte)  = _m_to_int(tmp64b);
      *(output_p + Eoffset2_byte + 1) = _m_to_int(_mm_srli_si64(tmp64c, 32));
      Eoffset2 += E2;
    }
    output_p++;
  } 
#endif
}
#else
/* OR one 16-bit word of packed output. Words strictly inside [lo, hi] belong to this group
 * alone; lo and hi can share bits with the neighbouring groups, which other tasks write at
 * the same time, so those take an atomic OR. Zero contributions (the bits past E of a
 * segment) are skipped: an ordinary |= 0 on a neighbour's word could still lose its bits. */
static inline void or16_group(uint16_t *out, uint32_t w, uint32_t v, uint32_t lo, uint32_t hi)
{
  const uint16_t b = (uint16_t)v;
  if (!b)
    return;
  if (w <= lo || w >= hi)
    __atomic_fetch_or(&out[w], b, __ATOMIC_RELAXED);
  else
    out[w] |= b;
}

/* 16 interleaver output bytes, bit j of each byte belonging to code block j, to 8 uint16 words: word j
 * holds bit j of bytes 0..15 (bit k from byte k). 8x8 bit-matrix transpose of each 8-byte half by three
 * delta swaps, then the two halves are zipped into words. */
static inline uint8x16_t bit_transpose_16x8(uint8x16_t in)
{
  uint64x2_t x = vreinterpretq_u64_u8(in), t;
  t = vandq_u64(veorq_u64(x, vshrq_n_u64(x, 7)), vdupq_n_u64(0x00AA00AA00AA00AAULL));
  x = veorq_u64(x, veorq_u64(t, vshlq_n_u64(t, 7)));
  t = vandq_u64(veorq_u64(x, vshrq_n_u64(x, 14)), vdupq_n_u64(0x0000CCCC0000CCCCULL));
  x = veorq_u64(x, veorq_u64(t, vshlq_n_u64(t, 14)));
  t = vandq_u64(veorq_u64(x, vshrq_n_u64(x, 28)), vdupq_n_u64(0x00000000F0F0F0F0ULL));
  x = veorq_u64(x, veorq_u64(t, vshlq_n_u64(t, 28)));
  const uint8x16_t b = vreinterpretq_u8_u64(x);
  return vzip1q_u8(b, vextq_u8(b, b, 8));
}

/* 64 interleaver output bytes to 8 uint64: word j holds bit j of bytes 0..63 (bit k from byte k) */
static inline void bit_transpose_64x8(const uint8_t *in, uint64_t w[8])
{
  const uint16x8_t a0 = vreinterpretq_u16_u8(bit_transpose_16x8(vld1q_u8(in)));
  const uint16x8_t a1 = vreinterpretq_u16_u8(bit_transpose_16x8(vld1q_u8(in + 16)));
  const uint16x8_t a2 = vreinterpretq_u16_u8(bit_transpose_16x8(vld1q_u8(in + 32)));
  const uint16x8_t a3 = vreinterpretq_u16_u8(bit_transpose_16x8(vld1q_u8(in + 48)));
  const uint32x4_t lo01 = vreinterpretq_u32_u16(vzip1q_u16(a0, a1)), lo23 = vreinterpretq_u32_u16(vzip1q_u16(a2, a3));
  const uint32x4_t hi01 = vreinterpretq_u32_u16(vzip2q_u16(a0, a1)), hi23 = vreinterpretq_u32_u16(vzip2q_u16(a2, a3));
  vst1q_u64(w, vreinterpretq_u64_u32(vzip1q_u32(lo01, lo23)));
  vst1q_u64(w + 2, vreinterpretq_u64_u32(vzip2q_u32(lo01, lo23)));
  vst1q_u64(w + 4, vreinterpretq_u64_u32(vzip1q_u32(hi01, hi23)));
  vst1q_u64(w + 6, vreinterpretq_u64_u32(vzip2q_u32(hi01, hi23)));
}

/* aarch64 write_task_output() run by each encoding task for its own group of up to 8 code
 * blocks, instead of serially on the calling thread after the join (that loop was ~27% of
 * L1_tx_thread at 4 layers). Same bit layout as write_task_output(); output must be zeroed.
 * Bit transposes turn 64 interleaver output bytes into 64 output bits of each of the 8 code
 * blocks, ORed in with one unaligned 64-bit access away from the words shared with the
 * neighbouring tasks (those take the atomic path). */
static void write_task_output_group(uint8_t *f,
                                    uint32_t E,
                                    uint8_t *f2,
                                    uint32_t E2,
                                    uint32_t E2_first_segment,
                                    uint32_t nb_segments,
                                    uint8_t *output,
                                    uint32_t Eoffset)
{
  uint16_t *out = (uint16_t *)output;
  const uint32_t Eend = Eoffset + E * E2_first_segment + E2 * (nb_segments - E2_first_segment);
  const uint32_t lo = Eoffset >> 4, hi = (Eend - 1) >> 4;
  uint64_t w[8] __attribute__((aligned(16))), w2[8] __attribute__((aligned(16)));

  // f and f2 are zeroed up to a multiple of 64 bytes past E and E2
  for (uint32_t i = 0; i < E2; i += 64) {
    if (i < E)
      bit_transpose_64x8(f + i, w);
    if (E2_first_segment < nb_segments)
      bit_transpose_64x8(f2 + i, w2);
    uint32_t Eoffset2 = Eoffset;
    for (uint32_t j = 0; j < nb_segments; j++) {
      const bool first = j < E2_first_segment;
      const uint64_t v = first ? (i < E ? w[j] : 0) : w2[j];
      if (v) {
        const uint32_t pos = Eoffset2 + i, W = pos >> 4, bit = pos & 15;
        if (W > lo && W + 4 < hi) {
          uint64_t o;
          memcpy(&o, out + W, sizeof(o));
          o |= v << bit;
          memcpy(out + W, &o, sizeof(o));
          if (bit)
            out[W + 4] |= (uint16_t)(v >> (64 - bit));
        } else {
          const unsigned __int128 x = (unsigned __int128)v << bit;
          for (uint32_t k = 0; k < 5; k++)
            or16_group(out, W + k, (uint16_t)(x >> (16 * k)), lo, hi);
        }
      }
      Eoffset2 += first ? E : E2;
    }
  }
}
#endif // !__aarch64__

/**
 * \typedef ldpc8blocks_args_t
 * \struct ldpc8blocks_args_s
 * \brief Arguments of an encoding task
 * encode up to 8 code blocks
 * \var nrLDPC_TB_encoding_parameters TB encoding parameters as defined in the coding library interface
 * \var impp encoder implementation specific parameters for the task
 * \var f first interleaver output to be filled by the task
 * \var f2 second interleaver output to be filled by the task
 * in case of a shift of E in the code blocks group processed by the task
 */
typedef struct ldpc8blocks_args_s {
  nrLDPC_TB_encoding_parameters_t *nrLDPC_TB_encoding_parameters;
  encoder_implemparams_t impp;
  uint8_t *f;
  uint8_t *f2;
} ldpc8blocks_args_t;

static void ldpc8blocks(void *p)
{
  ldpc8blocks_args_t *args = (ldpc8blocks_args_t *)p;
  nrLDPC_TB_encoding_parameters_t *nrLDPC_TB_encoding_parameters = args->nrLDPC_TB_encoding_parameters;
  encoder_implemparams_t *impp = &args->impp;

  uint8_t mod_order = nrLDPC_TB_encoding_parameters->Qm;
  uint16_t nb_rb = nrLDPC_TB_encoding_parameters->nb_rb;
  uint32_t A = nrLDPC_TB_encoding_parameters->A;

  unsigned int G = nrLDPC_TB_encoding_parameters->G;
  LOG_D(PHY, "dlsch coding A %d K %d G %d (nb_rb %d, mod_order %d)\n", A, impp->K, G, nb_rb, (int)mod_order);

  // nrLDPC_encoder output is in "d"
  // let's make this interface happy!
  uint8_t d[68 * 384] __attribute__((aligned(64)));
  uint8_t *c[nrLDPC_TB_encoding_parameters->C];
  unsigned int macro_segment, macro_segment_end;

  
  macro_segment = impp->first_seg;
  macro_segment_end = (impp->n_segments > impp->first_seg + 8) ? impp->first_seg + 8 : impp->n_segments;
  for (int r = 0; r < nrLDPC_TB_encoding_parameters->C; r++)
    c[r] = nrLDPC_TB_encoding_parameters->segments[r].c;
  start_single_meas(&nrLDPC_TB_encoding_parameters->segments[impp->first_seg].ts_ldpc_encode);
  LDPCencoder(c, d, impp);
  stop_single_meas(&nrLDPC_TB_encoding_parameters->segments[impp->first_seg].ts_ldpc_encode);
  // Compute where to place in output buffer that is concatenation of all segments

#ifdef DEBUG_LDPC_ENCODING
  LOG_D(PHY, "rvidx in encoding = %d\n", nrLDPC_TB_encoding_parameters->rv_index);
#endif
  const uint32_t E = nrLDPC_TB_encoding_parameters->segments[macro_segment].E;
  uint32_t E2=E;
  bool Eshift=false;
  uint32_t Emax = E;
  uint32_t E2_first_segment __attribute__((unused)) = macro_segment_end - macro_segment; // aarch64 only
  for (int s=macro_segment;s<macro_segment_end;s++)
      if (nrLDPC_TB_encoding_parameters->segments[s].E != E) {
	 E2=nrLDPC_TB_encoding_parameters->segments[s].E;
         E2_first_segment = s - macro_segment;
         Eshift=true;
         if(E2 > Emax)
           Emax = E2;
         break;
      }	 
    

  LOG_D(NR_PHY,
        "Rate Matching, Code segment %d...%d/%d (coded bits (G) %u, E %d, E2 %d Filler bits %d, Filler offset %d mod_order %d, nb_rb "
          "%d,nrOfLayer %d)...\n",
        macro_segment,
        macro_segment_end,
        impp->n_segments,
        G,
        E,E2,
        impp->F,
        impp->K - impp->F - 2 * impp->Zc,
        mod_order,
        nb_rb,
        nrLDPC_TB_encoding_parameters->nb_layers);
/*
  printf("Rate Matching, Code segment %d...%d/%d (coded bits (G) %u, E %d, E2 %d Filler bits %d, Filler offset %d mod_order %d, nb_rb "
          "%d,nrOfLayer %d)...\n",
        macro_segment,
        macro_segment_end,
        impp->n_segments,
        G,
        E,E2,
        impp->F,
        impp->K - impp->F - 2 * impp->Zc,
        mod_order,
        nb_rb,
        nrLDPC_TB_encoding_parameters->nb_layers);
*/
  uint32_t Tbslbrm = nrLDPC_TB_encoding_parameters->tbslbrm;

  uint8_t e[Emax] __attribute__((aligned(64)));
  // Interleaver outputs are stored in the output arrays
  uint8_t *f = args->f;
  uint8_t *f2 = args->f2;
  bzero(e, Emax);
  bzero(f, ceil_mod(E, 64));
  if (Eshift) {
    bzero(f2, ceil_mod(E2, 64));
  }
  if (nr_rate_matching_ldpc(Tbslbrm,
                            impp->BG,
                            impp->Zc,
                            d,
                            e,
                            impp->n_segments,
                            impp->F,
                            impp->K - impp->F - 2 * impp->Zc,
                            nrLDPC_TB_encoding_parameters->rv_index,
                            Emax)
      < 0)
    LOG_E(NR_PHY,
          "Rate matching failed, code segments %d...%d/%d (A %d, G %u, E %u, Kr %d, F %d, Zc %d, rv %d), sending zeroed block\n",
          macro_segment,
          macro_segment_end,
          impp->n_segments,
          A,
          G,
          Emax,
          impp->K,
          impp->F,
          impp->Zc,
          nrLDPC_TB_encoding_parameters->rv_index);

  nr_interleaving_ldpc(E,
                       mod_order,
                       e,
                       f);
  if (Eshift)
    nr_interleaving_ldpc(E2,
                         mod_order,
                         e,
                         f2);

#if defined(__aarch64__)
  uint32_t Eoffset = 0;
  for (int s = 0; s < macro_segment; s++)
    Eoffset += nrLDPC_TB_encoding_parameters->segments[s].E;
  write_task_output_group(f, E, f2, E2, E2_first_segment, macro_segment_end - macro_segment, impp->output, Eoffset);
#endif

  completed_task_ans(impp->ans);
}

static int nrLDPC_launch_TB_encoding(nrLDPC_slot_encoding_parameters_t *nrLDPC_slot_encoding_parameters,
                                      int dlsch_id,
                                      thread_info_tm_t *t_info,
                                      uint8_t **f,
                                      uint8_t **f2)
{
  nrLDPC_TB_encoding_parameters_t *nrLDPC_TB_encoding_parameters = &nrLDPC_slot_encoding_parameters->TBs[dlsch_id];

  encoder_implemparams_t common_segment_params = {
    .n_segments = nrLDPC_TB_encoding_parameters->C,
    .Kb = nrLDPC_TB_encoding_parameters->Kb,
    .Zc = nrLDPC_TB_encoding_parameters->Z,
    .BG = nrLDPC_TB_encoding_parameters->BG,
    .output = nrLDPC_TB_encoding_parameters->output, 
    .K = nrLDPC_TB_encoding_parameters->K,
    .F = nrLDPC_TB_encoding_parameters->F,
  };

  const size_t n_tasks = (common_segment_params.n_segments + 7) >> 3;

  for (int j = 0; j < n_tasks; j++) {
    ldpc8blocks_args_t *perJobImpp = &((ldpc8blocks_args_t *)t_info->buf)[t_info->len];
    DevAssert(t_info->len < t_info->cap);
    t_info->len += 1;

    perJobImpp->impp = common_segment_params;
    perJobImpp->impp.first_seg = j * 8;
    perJobImpp->impp.ans = t_info->ans;
    perJobImpp->nrLDPC_TB_encoding_parameters = nrLDPC_TB_encoding_parameters;
    perJobImpp->f = f[j];
    perJobImpp->f2 = f2[j];
  }
  return n_tasks;
}

/* The 8-block tasks of a slot, taken in turn by the caller and the pool workers, so that the caller's core encodes
 * too instead of idling in join_task_ans(). */
typedef struct {
  ldpc8blocks_args_t *arr;
  int n;
  _Atomic int next;
  task_ans_t *ans;
} enc_drain_t;

static void enc_drain_run(enc_drain_t *d)
{
  int i;
  while ((i = atomic_fetch_add_explicit(&d->next, 1, memory_order_relaxed)) < d->n)
    ldpc8blocks(&d->arr[i]);
}

static void enc_drain(void *arg)
{
  enc_drain_t *d = arg;
  enc_drain_run(d);
  completed_task_ans(d->ans); // d is on the caller's stack: it waits for every helper
}

int nrLDPC_coding_encoder(nrLDPC_slot_encoding_parameters_t *nrLDPC_slot_encoding_parameters)
{
  int nbTasks = 0;

  uint32_t Emax = 0;
  for (int dlsch_id = 0; dlsch_id < nrLDPC_slot_encoding_parameters->nb_TBs; dlsch_id++) {
    // Compute number of tasks to encode TB
    nrLDPC_TB_encoding_parameters_t *nrLDPC_TB_encoding_parameters = &nrLDPC_slot_encoding_parameters->TBs[dlsch_id];
    size_t n_seg = (nrLDPC_TB_encoding_parameters->C / 8 + ((nrLDPC_TB_encoding_parameters->C & 7) == 0 ? 0 : 1));
    nbTasks += n_seg;

    // Search for maximum E for sizing encoder output f and f2
    for (int seg_id = 0; seg_id < nrLDPC_TB_encoding_parameters->C; seg_id++) {
      uint32_t E = nrLDPC_TB_encoding_parameters->segments[seg_id].E;
      Emax = E > Emax ? E : Emax;
    }
  }

  // Create f and f2 to old encoding tasks outputs
  uint32_t Emax_ceil_mod = ceil_mod(Emax, 64);
  uint8_t f[nbTasks][Emax_ceil_mod] __attribute__((aligned(64)));
  uint8_t f2[nbTasks][Emax_ceil_mod] __attribute__((aligned(64)));

  ldpc8blocks_args_t arr[nbTasks];
  // helpers: the pool workers, less the caller if it is one of them
  tpool_t *pool = nrLDPC_slot_encoding_parameters->threadPool;
  int n_helpers = pool ? (int)pool->len_thr - (get_tpool_worker_index() >= 0 ? 1 : 0) : 0;
  if (n_helpers > nbTasks - 1)
    n_helpers = nbTasks - 1;
  if (n_helpers < 0)
    n_helpers = 0;
  task_ans_t ans;
  init_task_ans(&ans, nbTasks + n_helpers);
  thread_info_tm_t t_info = {.buf = (uint8_t *)arr, .len = 0, .cap = nbTasks, .ans = &ans};

  int nbEncode = 0;
  nbTasks = 0;
  for (int dlsch_id = 0; dlsch_id < nrLDPC_slot_encoding_parameters->nb_TBs; dlsch_id++) {
    // For easier indexing we store the pointers to sub arrays of f and f2 in pointer arrays
    // Then a function to which we pass the pointer arrays can directly use f_2d[j] ans f2_2d[j]
    nrLDPC_TB_encoding_parameters_t *nrLDPC_TB_encoding_parameters = &nrLDPC_slot_encoding_parameters->TBs[dlsch_id];
    size_t n_seg = (nrLDPC_TB_encoding_parameters->C / 8 + ((nrLDPC_TB_encoding_parameters->C & 7) == 0 ? 0 : 1));
    uint8_t *f_2d[n_seg];
    uint8_t *f2_2d[n_seg];
    for (int j = 0; j < n_seg; j++) {
      f_2d[j] = &f[nbTasks + j][0];
      f2_2d[j] = &f2[nbTasks + j][0];
    }

    // Launch tasks encoding TB
    nbEncode += nrLDPC_launch_TB_encoding(nrLDPC_slot_encoding_parameters, dlsch_id, &t_info, f_2d, f2_2d);

    nbTasks += n_seg;
  }
  if (nbEncode < nbTasks) {
    completed_many_task_ans(&ans, nbTasks - nbEncode);
  }
  enc_drain_t drain = {.arr = arr, .n = nbEncode, .next = 0, .ans = &ans};
  for (int h = 0; h < n_helpers; h++)
    pushTpool(pool, (task_t){.func = enc_drain, .args = &drain});
  enc_drain_run(&drain);
  join_task_ans(&ans);

#if !defined(__aarch64__) // aarch64: each task wrote its own group (write_task_output_group)
  // Write output
  nbTasks = 0;
  for (int dlsch_id = 0; dlsch_id < nrLDPC_slot_encoding_parameters->nb_TBs; dlsch_id++) {
    nrLDPC_TB_encoding_parameters_t *nrLDPC_TB_encoding_parameters = &nrLDPC_slot_encoding_parameters->TBs[dlsch_id];
    uint32_t C = nrLDPC_TB_encoding_parameters->C;
    size_t n_seg = (C / 8 + ((C & 7) == 0 ? 0 : 1));

    for (int j = 0; j < n_seg; j++) {
      unsigned int macro_segment = j * 8;
      unsigned int macro_segment_end = (C > macro_segment + 8) ? macro_segment + 8 : C;
      const uint32_t E = nrLDPC_TB_encoding_parameters->segments[macro_segment].E;
      uint32_t E2 = E, E2_first_segment = macro_segment_end - macro_segment;
      uint32_t Emax = E;
      for (int s = macro_segment; s < macro_segment_end; s++) {
        if (nrLDPC_TB_encoding_parameters->segments[s].E != E) {
           E2 = nrLDPC_TB_encoding_parameters->segments[s].E;
           E2_first_segment = s-macro_segment;
           if(E2 > Emax)
             Emax = E2;
           break;
        }
      }

 
      uint32_t Eoffset=0;
      for (int s=0; s<macro_segment; s++)
        Eoffset += (nrLDPC_TB_encoding_parameters->segments[s].E); 

      write_task_output(&f[nbTasks + j][0],
                        E,
                        &f2[nbTasks + j][0],
                        E2,
                        E2_first_segment,
                        macro_segment_end - macro_segment,
                        nrLDPC_TB_encoding_parameters->output,
                        Eoffset);


    }
    nbTasks += n_seg;
  }
#endif

  return 0;
}
