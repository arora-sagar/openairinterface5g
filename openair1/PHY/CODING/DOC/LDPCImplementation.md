<!-- SPDX-License-Identifier: CC-BY-4.0 -->

# LDPC coding implementation
This document gives an overview of the different LDPC coding implementations (functional or not) available with Open Air Interface.

[[_TOC_]]

The LDPC encoder and decoder are implemented in a shared library, dynamically loaded at run-time using the [oai shared library loader](../../../../common/utils/DOC/loader.md).
Two types of library are available with two different interfaces. There are libraries implementing the encoder and decoder of slots and libraries implementing the encoder and decoder of code segments.

## LDPC slot coding
The interface of the library is defined in [nrLDPC_coding_interface.h](../nrLDPC_coding/nrLDPC_coding_interface.h).
The code loading the LDPC library is in [nrLDPC_coding_interface_load.c](../nrLDPC_coding/nrLDPC_coding_interface_load.c), in function `load_nrLDPC_coding_interface`, which must be called at init time.

### Selecting the LDPC library at run time

By default the function `int load_nrLDPC_coding_interface(void)` looks for `libldpc.so`.\
This default behavior can be changed using the oai loader configuration options in the configuration file or from the command line as shown below:

#### Examples of ldpc shared lib selection when running nr softmodem's:

loading default `libldpc.so`:

```
./nr-softmodem -O libconfig:gnb.band78.tm1.106PRB.usrpx300.conf:dbgl5
```

`libldpc.so` has its decoder implemented in [nrLDPC_coding_segment_decoder.c](../nrLDPC_coding/nrLDPC_coding_segment/nrLDPC_coding_segment_decoder.c).\
Its encoder is implemented in [nrLDPC_coding_segment_encoder.c](../nrLDPC_coding/nrLDPC_coding_segment/nrLDPC_coding_segment_encoder.c).

loading `libldpc_aal.so` instead of `libldpc.so`:

`make ldpc_aal`

This command creates the `libldpc_aal.so` shared library.

```
Building C object CMakeFiles/ldpc_aal.dir/openair1/PHY/CODING/nrLDPC_coding/nrLDPC_coding_aal/nrLDPC_coding_aal.c.o
Linking C shared module libldpc_aal.so
```

At runtime, to successfully use LDPC accelerators (e.g., Xilinx T2/Intel ACCs), you will need to install the corresponding drivers and tools.
Please refer to the dedicated documentation at [LDPC_OFFLOAD_SETUP.md](../../../../doc/LDPC_OFFLOAD_SETUP.md).

```
./nr-softmodem -O  libconfig:gnb.band78.sa.fr1.106PRB.usrpb210.conf:dbgl5 --rfsim --rfsimulator.[0].serveraddr server  --log_config.gtpu_log_level info  --loader.ldpc.shlibversion _aal --nrLDPC_coding_aal.dpdk_dev 01:00.0 --nrLDPC_coding_aal.dpdk_core_list 0-1
```

`libldpc_aal.so` has its decoder and its encoder implemented in [nrLDPC_coding_aal.c](../nrLDPC_coding/nrLDPC_coding_aal/nrLDPC_coding_aal.c).

#### Examples of ldpc shared lib selection when running ldpctest:

Slot coding libraries cannot be used yet within ldpctest.

But they can be used within nr_ulsim, nr_dlsim, nr_ulschsim and nr_dlschsim.\
In these PHY simulators, using the slot coding libraries is enabled in the exact same way as in nr-softmodem.

### LDPC libraries
Libraries implementing the slotwise LDPC coding must be named `libldpc<_version>.so`. They must implement four functions: `nrLDPC_coding_init`, `nrLDPC_coding_shutdown`, `nrLDPC_coding_decoder` and `nrLDPC_coding_encoder`. The prototypes for these functions is defined in [nrLDPC_coding_interface.h](../nrLDPC_coding/nrLDPC_coding_interface.h).

`libldpc.so` is completed.

`libldpc_aal.so` is completed.

## LDPC segment coding
The interface of the library is defined in [nrLDPC_defs.h](../nrLDPC_defs.h) as typedefs of the functions of the interface.
The name of the functions implementing these typedefs can be found in [nrLDPC_extern.h](../nrLDPC_extern.h).

LDPC segment coding libraries are not loaded directly by OAI but are statically linked in libraries implementing the LDPC slot coding interface using an adaptation layer between the slot coding interface and the segment coding interface.  
This way, these libraries can be loaded to implement the slot coding interface as well as the segment coding interface in `ldpctest`.  
`ldpctest` therefore loads directly the segment coding interface with the loader implemented in [nrLDPC_load.c](../nrLDPC_load.c) as function `load_nrLDPClib`.

### Selecting the LDPC library at run time

By default the function `int load_nrLDPClib(void)` looks for `libldpc.so`, this default behavior can be changed using the oai loader configuration options in the configuration file or from the command line as shown below:

#### Examples of ldpc shared lib selection when running nr softmodem's:

loading `libldpc_orig.so` instead of `libldpc.so`:

```
./nr-softmodem -O libconfig:gnb.band78.tm1.106PRB.usrpx300.conf:dbgl5  --loader.ldpc.shlibversion _orig
```

A mechanism to select ldpc implementation is also available in the `ldpctest` phy simulator via the `-v` option, which can be used to specify the version of the ldpc shared library to be used.

#### Examples of ldpc shared lib selection when running ldpctest:

Loading libldpc_orig.so, the legacy implementation of the ldpc decoder:

```
$ ./ldpctest -v _orig
```

### LDPC libraries
The prototypes for the functions of the interface are defined in [nrLDPC_defs.h](../nrLDPC_defs.h) as typedefs.
Libraries implementing the LDPC algorithms must be named `libldpc<_version>.so`, they must implement four functions with the names and types:
* `LDPCinit` implementing type `LDPC_initfunc_t *`
* `LDPCshutdown` implementing type `LDPC_shutdownfunc_t *`
* `LDPCdecoder` implementing type `LDPC_decoderfunc_t *`
* `LDPCencoder` implementing type `LDPC_encoderfunc_t *`
* `LDPCencoder32` implementing type `LDPC_encoderfunc32_t *`, specifically for
  CUDA offload. This is not used by the LDPC slot coding interface, but must be
  defined in a shared library to load successfully.

## aarch64 implementation for `libldpc.so`

The decoder changes below are compiled on aarch64 only (tuned on a Cortex-A72, NXP LX2160A, 32 KB L1D); x86 keeps the
AVX2/AVX512 flooding decoder. Some encoder changes apply to every platform, as marked. No configuration change is needed.

### Decoder

The flooding decoder makes about 10 passes per iteration over edge-sized buffers (55 KB each at BG1 rate 2/3), which is
memory bound on a 32 KB L1D: 678 us per code block at BG1 R2/3. The aarch64 build instead uses a layered (row-serial)
normalized min-sum decoder ([nrLDPC_layered_neon.h](../nrLDPC_decoder/nrLDPC_layered_neon.h)):

* one check-node row at a time against the posterior LLRs, which stay in cache; each check-node message is read and
  written once per iteration; min1/min2 normalized min-sum (x3/4); layered scheduling needs about half the iterations;
* the parity check matrix comes from the LUTs `nrLDPC_init()` already selected, so every BG / Zc / rate is covered;
* rows whose degree-1 parity column was not transmitted are dropped: they pass 0 to every other column (more than half of
  the BG1 rows at rate ~0.55), the output is unchanged;
* the posteriors are saturating int8 (16 lanes per instruction). Once a posterior saturates, removing the previous
  message no longer gives the right sum and the decoder can stay trapped, mostly at low code rate where the punctured
  columns sum messages from up to ~30 rows. The check-node messages are therefore capped at 40
  (`NR_LDPC_LAYERED_MAX_MSG`), chosen with `ldpctest` over all code rates and SNRs;
* the input LLRs are scaled down before decoding, also for int8 headroom. Their scale depends on the modulation, the layer
  count and the MIMO detector, so the decoder measures the mean |LLR| of the received LLRs and scales it to 22
  (`NR_LDPC_LAYERED_MEAN_TARGET`), or 14 with 40 or more active rows (code rate below ~0.35), where a posterior sums
  more messages. Both values were chosen by BLER over 1, 2 and 4 layers.

The NEON hard decision and `bnProcPc` replace the SIMDe AVX2 paths used by the flooding decoder on aarch64
(llr2bit 11.3 us per CB, bnProcPc 29.6 us per iteration at BG1 R2/3 before).

### Encoder

* aarch64: each encoding task packs its own group of up to 8 code blocks into the output buffer (an 8x8 bit transpose per 16
  bytes, no vector-to-general-register moves) instead of the caller packing all of them after the join; that serial loop
  was ~27% of the TX thread at 4 layers.
* All platforms: the caller takes encoding tasks alongside the pool workers instead of blocking in the join (with a 2-core encoding
  pool one core used to idle).
* All platforms: lifting sizes without a generated encoder (BG1 Zc < 176, BG2 Zc < 72), used by small TBs, now use a vectorised
  generator-matrix encoder instead of the byte-wise fallback `encode_parity_check_part_orig()`: bit-exact for every BG,
  lifting size and Kb (1530 random cases); BG1 Zc 144 on A72 1538 -> 63 us, on x86 175 -> 12 us.

### Run-time option

On aarch64, `OAI_LDPC_DECODER=flooding` in the environment, read when the library is loaded, selects the flooding decoder
instead of the layered one.
