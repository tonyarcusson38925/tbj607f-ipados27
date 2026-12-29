/*
 * Host unit tests for patched osfmk/arm64/nopac_emulate.c (including
 * tbj607f-a77-isa-compat.patch additions: LDAPR, LDAPUR/STLUR, FRINTTS,
 * and FJCVTZS FPSR flags).
 *
 * Compile directly against the patched nopac_emulate.c with -DNOPAC_HOST_TEST.
 */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <arm64/nopac_emulate.h>

#define NZCV_N (1u << 31)
#define NZCV_Z (1u << 30)
#define NZCV_C (1u << 29)
#define NZCV_V (1u << 28)

#define FPSR_IOC (1u << 0)
#define FPSR_IXC (1u << 4)
#define FPSR_IDC (1u << 7)
#define FPCR_FZ  (1u << 24)

static uint8_t mem[256];

static int
host_load64(void *cookie, uint64_t address, uint64_t *value)
{
	(void)cookie;
	if (address + 8 > sizeof(mem)) {
		return -1;
	}
	memcpy(value, mem + address, 8);
	return 0;
}

static int
host_load_sized(void *cookie, uint64_t address, unsigned size, uint64_t *value)
{
	(void)cookie;
	if (address + size > sizeof(mem) || (size != 1 && size != 2 && size != 4 && size != 8)) {
		return -1;
	}
	*value = 0;
	memcpy(value, mem + address, size);
	return 0;
}

static int
host_store_sized(void *cookie, uint64_t address, unsigned size, uint64_t value)
{
	(void)cookie;
	if (address + size > sizeof(mem) || (size != 1 && size != 2 && size != 4 && size != 8)) {
		return -1;
	}
	memcpy(mem + address, &value, size);
	return 0;
}

static struct nopac_context
make_ctx(void)
{
	struct nopac_context ctx;
	memset(&ctx, 0, sizeof(ctx));
	ctx.pc = 0x1000;
	ctx.sp = 64;
	ctx.has_fp = true;
	ctx.load64 = host_load64;
	ctx.load_sized = host_load_sized;
	ctx.store_sized = host_store_sized;
	return ctx;
}

static uint64_t
f64_bits(double v)
{
	uint64_t b;
	memcpy(&b, &v, 8);
	return b;
}

static uint32_t
f32_bits(float v)
{
	uint32_t b;
	memcpy(&b, &v, 4);
	return b;
}

static void
test_pac_and_branches(void)
{
	struct nopac_context ctx = make_ctx();
	ctx.x[5] = 0x5000;
	ctx.x[16] = 0x77;
	ctx.x[30] = 0x3000;

	assert(nopac_emulate_instruction(0xDAC10A05u, &ctx) == NOPAC_DONE && ctx.pc == 0x1004);
	assert(nopac_emulate_instruction(0xD71F0CB0u, &ctx) == NOPAC_DONE && ctx.pc == 0x5000);
	ctx.pc = 0x1000;
	assert(nopac_emulate_instruction(0xD73F0CB0u, &ctx) == NOPAC_DONE && ctx.pc == 0x5000 && ctx.x[30] == 0x1004);
	ctx.x[30] = 0x3000;
	assert(nopac_emulate_instruction(0xD65F0FFFu, &ctx) == NOPAC_DONE && ctx.pc == 0x3000);
	ctx.pc = 0x1000;
	assert(nopac_emulate_instruction(0x9AC130A0u, &ctx) == NOPAC_DONE); /* PACGA X0, X5, X1 */
	assert(ctx.x[0] == (ctx.x[5] ^ (ctx.x[1] >> 13 | ctx.x[1] << 51)));
	assert(nopac_emulate_instruction(0x9ADF30A0u, &ctx) == NOPAC_DONE && ctx.x[0] == ctx.x[5]); /* Rm=31 */
	assert(nopac_emulate_instruction(0xD4200020u, &ctx) == NOPAC_UNHANDLED);
}

static void
test_ldapr(void)
{
	memset(mem, 0, sizeof(mem));
	uint64_t val = 0x1122334455667788ull;
	memcpy(mem + 16, &val, 8);
	/* unaligned at 69 (non-overlapping with 16..23) */
	memcpy(mem + 69, &val, 8);

	struct nopac_context ctx = make_ctx();
	ctx.x[1] = 16;

	assert(nopac_emulate_instruction(0x38BFC020u, &ctx) == NOPAC_DONE && ctx.x[0] == 0x88ull);
	assert(nopac_emulate_instruction(0x78BFC020u, &ctx) == NOPAC_DONE && ctx.x[0] == 0x7788ull);
	assert(nopac_emulate_instruction(0xB8BFC020u, &ctx) == NOPAC_DONE && ctx.x[0] == 0x55667788ull);
	assert(nopac_emulate_instruction(0xF8BFC020u, &ctx) == NOPAC_DONE && ctx.x[0] == val);

	/* Unaligned X load & SP base */
	ctx.sp = 69;
	assert(nopac_emulate_instruction(0xF8BFC3E2u, &ctx) == NOPAC_DONE && ctx.x[2] == val);
	/* Rt=31 writes nothing */
	assert(nopac_emulate_instruction(0xF8BFC3FFu, &ctx) == NOPAC_DONE);
}

static void
test_ldapur_stlur(void)
{
	memset(mem, 0, sizeof(mem));
	struct nopac_context ctx = make_ctx();
	ctx.x[1] = 40;
	ctx.x[2] = 0xA1B2C3D4E5F68799ull;

	/* STLUR X2, [X1, #-8] => addr 32 */
	assert(nopac_emulate_instruction(0xD91F8022u, &ctx) == NOPAC_DONE);
	uint64_t readback = 0;
	memcpy(&readback, mem + 32, 8);
	assert(readback == ctx.x[2]);

	/* LDAPUR X0, [X1, #-8] */
	assert(nopac_emulate_instruction(0xD95F8020u, &ctx) == NOPAC_DONE && ctx.x[0] == ctx.x[2]);
	/* LDAPUR W0, [X1, #-8] */
	assert(nopac_emulate_instruction(0x995F8020u, &ctx) == NOPAC_DONE && ctx.x[0] == 0xE5F68799ull);
	/* LDAPURSB X0, [X1, #-8] (0x99 -> -103) */
	assert(nopac_emulate_instruction(0x199F8020u, &ctx) == NOPAC_DONE && ctx.x[0] == (uint64_t)(int64_t)-103);
	/* LDAPURSB W0, [X1, #-8] (0x99 -> 0xFFFFFF99) */
	assert(nopac_emulate_instruction(0x19DF8020u, &ctx) == NOPAC_DONE && ctx.x[0] == 0xFFFFFF99ull);
	/* LDAPURSH X0, [X1, #-8] (0x8799 -> sign-ext 64) */
	assert(nopac_emulate_instruction(0x599F8020u, &ctx) == NOPAC_DONE && ctx.x[0] == (uint64_t)(int64_t)(int16_t)0x8799);
	/* LDAPURSW X0, [X1, #-8] (0xE5F68799 -> sign-ext 64) */
	assert(nopac_emulate_instruction(0x999F8020u, &ctx) == NOPAC_DONE && ctx.x[0] == (uint64_t)(int64_t)(int32_t)0xE5F68799);

	/* STLURB W2, [X1, #+3] */
	assert(nopac_emulate_instruction(0x19003022u, &ctx) == NOPAC_DONE && mem[43] == 0x99);
	/* Reserved encodings return NOPAC_UNHANDLED */
	assert(nopac_emulate_instruction(0xD9800020u, &ctx) == NOPAC_UNHANDLED); /* opc=2, size=3 */
	assert(nopac_emulate_instruction(0x99C00020u, &ctx) == NOPAC_UNHANDLED); /* opc=3, size=2 */
	assert(nopac_emulate_instruction(0xD9C00020u, &ctx) == NOPAC_UNHANDLED); /* opc=3, size=3 */
}

static void
test_fjcvtzs(void)
{
	struct {
		uint64_t bits;
		uint32_t fpcr;
		uint32_t want_w;
		uint32_t want_nzcv;
		uint32_t want_fpsr;
	} cases[] = {
		{ f64_bits(0.0),             0,       0u,          NZCV_Z, 0 },
		{ 0x8000000000000000ull,     0,       0u,          0,      0 },          /* -0.0 => Z=0 */
		{ f64_bits(1.0),             0,       1u,          NZCV_Z, 0 },
		{ f64_bits(-1.0),            0,       0xFFFFFFFFu, NZCV_Z, 0 },
		{ f64_bits(1.5),             0,       1u,          0,      FPSR_IXC },
		{ f64_bits(-2.5),            0,       0xFFFFFFFEu, 0,      FPSR_IXC },
		{ f64_bits(0.5),             0,       0u,          0,      FPSR_IXC },
		{ f64_bits(2147483647.0),    0,       2147483647u, NZCV_Z, 0 },
		{ f64_bits(2147483648.0),    0,       0x80000000u, 0,      FPSR_IOC },
		{ f64_bits(-2147483648.0),   0,       0x80000000u, NZCV_Z, 0 },
		{ f64_bits(-2147483649.0),   0,       0x7FFFFFFFu, 0,      FPSR_IOC },
		{ f64_bits(4294967301.0),    0,       5u,          0,      FPSR_IOC },
		{ f64_bits(INFINITY),        0,       0u,          0,      FPSR_IOC },
		{ f64_bits(NAN),             0,       0u,          0,      FPSR_IOC },
		{ 0x0000000000000001ull,     0,       0u,          0,      FPSR_IXC },   /* subnormal */
		{ 0x0000000000000001ull,     FPCR_FZ, 0u,          0,      FPSR_IDC },   /* subnormal FZ */
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		struct nopac_context ctx = make_ctx();
		ctx.d[1] = cases[i].bits;
		ctx.fpcr = cases[i].fpcr;
		assert(nopac_emulate_instruction(0x1E7E0020u, &ctx) == NOPAC_DONE);
		assert(ctx.x[0] == cases[i].want_w);
		assert(ctx.nzcv == cases[i].want_nzcv);
		assert(ctx.fpsr == cases[i].want_fpsr);
	}
	/* Without FP state, FJCVTZS returns NOPAC_UNHANDLED */
	struct nopac_context nofp = make_ctx();
	nofp.has_fp = false;
	assert(nopac_emulate_instruction(0x1E7E0020u, &nofp) == NOPAC_UNHANDLED);
}

static void
test_frintts(void)
{
	/* Double FRINT32Z (0x1E684020), FRINT32X (0x1E68C020), FRINT64Z (0x1E694020), FRINT64X (0x1E69C020) */
	struct {
		uint32_t insn;
		uint32_t rmode;
		uint64_t in;
		uint64_t want;
		uint32_t want_fpsr;
	} dcases[] = {
		{ 0x1E684020u, 0, f64_bits(2.9),           f64_bits(2.0),            FPSR_IXC },
		{ 0x1E684020u, 0, f64_bits(-2.9),          f64_bits(-2.0),           FPSR_IXC },
		{ 0x1E68C020u, 0, f64_bits(0.5),           f64_bits(0.0),            FPSR_IXC }, /* RN even */
		{ 0x1E68C020u, 0, f64_bits(1.5),           f64_bits(2.0),            FPSR_IXC }, /* RN even */
		{ 0x1E68C020u, 0, f64_bits(2.5),           f64_bits(2.0),            FPSR_IXC }, /* RN even */
		{ 0x1E68C020u, 0, f64_bits(-0.5),          0x8000000000000000ull,    FPSR_IXC }, /* -0.0 */
		{ 0x1E68C020u, 1, f64_bits(0.1),           f64_bits(1.0),            FPSR_IXC }, /* RP */
		{ 0x1E68C020u, 1, f64_bits(-0.1),          0x8000000000000000ull,    FPSR_IXC }, /* RP */
		{ 0x1E68C020u, 2, f64_bits(-0.1),          f64_bits(-1.0),           FPSR_IXC }, /* RM */
		{ 0x1E68C020u, 2, f64_bits(0.1),           f64_bits(0.0),            FPSR_IXC }, /* RM */
		{ 0x1E68C020u, 3, f64_bits(2.9),           f64_bits(2.0),            FPSR_IXC }, /* RZ */
		{ 0x1E684020u, 0, f64_bits(2147483648.0),  f64_bits(-2147483648.0),  FPSR_IOC }, /* +2^31 ovf */
		{ 0x1E684020u, 0, f64_bits(-2147483648.0), f64_bits(-2147483648.0),  0 },        /* exact -2^31 */
		{ 0x1E684020u, 0, f64_bits(-2147483649.0), f64_bits(-2147483648.0),  FPSR_IOC }, /* < -2^31 ovf */
		{ 0x1E68C020u, 1, f64_bits(2147483647.5),  f64_bits(-2147483648.0),  FPSR_IOC }, /* RP carry ovf */
		{ 0x1E68C020u, 2, f64_bits(-2147483647.5), f64_bits(-2147483648.0),  FPSR_IXC }, /* RM exact -2^31 */
		{ 0x1E694020u, 0, f64_bits(2147483648.0),  f64_bits(2147483648.0),   0 },        /* fits 64-bit */
		{ 0x1E694020u, 0, f64_bits(9223372036854775808.0),  f64_bits(-9223372036854775808.0), FPSR_IOC },
		{ 0x1E694020u, 0, f64_bits(-9223372036854775808.0), f64_bits(-9223372036854775808.0), 0 },
		{ 0x1E684020u, 0, f64_bits(NAN),           f64_bits(-2147483648.0),  FPSR_IOC },
		{ 0x1E694020u, 0, f64_bits(-INFINITY),     f64_bits(-9223372036854775808.0), FPSR_IOC },
		{ 0x1E684020u, 0, 0x8000000000000000ull,   0x8000000000000000ull,    0 },
		{ 0x1E684020u, 0, 0x0000000000000001ull,   0ull,                     FPSR_IXC },
	};
	for (size_t i = 0; i < sizeof(dcases) / sizeof(dcases[0]); i++) {
		struct nopac_context ctx = make_ctx();
		ctx.d[1] = dcases[i].in;
		ctx.fpcr = dcases[i].rmode << 22;
		assert(nopac_emulate_instruction(dcases[i].insn, &ctx) == NOPAC_DONE);
		assert(ctx.d[0] == dcases[i].want);
		assert(ctx.fpsr == dcases[i].want_fpsr);
	}

	/* Single-precision checks: verify upper 32 bits of d[0] are zeroed */
	struct nopac_context sctx = make_ctx();
	sctx.d[0] = 0xDEADBEEFDEADBEEFull;
	sctx.d[1] = 0xCAFEBABE00000000ull | f32_bits(1.5f);
	sctx.fpcr = 0; /* RN -> 2.0f */
	assert(nopac_emulate_instruction(0x1E28C020u, &sctx) == NOPAC_DONE);
	assert(sctx.d[0] == (uint64_t)f32_bits(2.0f));
	assert(sctx.fpsr == FPSR_IXC);

	sctx = make_ctx();
	sctx.d[1] = f32_bits(2147483648.0f);
	assert(nopac_emulate_instruction(0x1E284020u, &sctx) == NOPAC_DONE);
	assert(sctx.d[0] == (uint64_t)f32_bits(-2147483648.0f));
	assert(sctx.fpsr == FPSR_IOC);
}

int
main(void)
{
	test_pac_and_branches();
	test_ldapr();
	test_ldapur_stlur();
	test_fjcvtzs();
	test_frintts();
	puts("test_tbj607f_isa: ALL PASSED");
	return 0;
}
