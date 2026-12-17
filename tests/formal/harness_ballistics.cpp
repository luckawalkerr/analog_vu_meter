// Bounded model check (CBMC) de P7a/P7b sobre VUBallistics::process():
// saida finita e dentro de [minVu, maxVu]. Sem VuAudioDsp.cpp.
//
// NAO e prova de "codigo sem bug": e model checking limitado por --unwind,
// sobre uma base de confianca (front-end C++ do CBMC 6.11, shims, finitef
// caseiro, semantica de float do solver). Ferramenta exploratoria; o gate
// executavel sao test_dsp, test_scale e test_skin_import.
//
// Precondicoes declaradas (assume):
//   H0: valor inicial em [minVu, maxVu], velocidade 0
//   H2: sem guard isfinite no codigo (decisao do usuario)
//   H3: minVu < maxVu finitos. NOTA: sem faixa fisica, o solver escolhe
//       minVu ~ -3e38 / maxVu ~ +3e38 e target - value_ estoura (inf):
//       contraexemplo valido pelo modelo, inutil na pratica. Com a faixa
//       fisica de escala VU (minVu >= -60 && maxVu <= 20, testada em copia)
//       process.overflow.5 fecha; P7a/P7b/overflow.6 ficam dificeis demais
//       para fechar no tempo de solver (sem contraexemplo).
//   H4: 1e-6 <= dt <= 0.050 (maximo de uma chamada)
//   H5: 1 <= frames*channels <= 64
//
// Limitacoes do CBMC 6.11 (640889b):
//   - nao aplica NSDMI (freqPos_/dampPos_/freqNeg_/dampNeg_ ficam nondet);
//     por isso setMobility() e chamado aqui (contrato real: MainWindow).
//   - mobilidade nondet com sqrt/log10 simbolico estoura o tempo do solver;
//     setMobility(1.0f, 1.0f) cobre um ponto do range.
//
// Resultado 2026-12-17 (--unwind 16, um cbmc --property por id, xargs -P 8):
//   186 propriedades: 179 SUCCESS, 4 FAILURE (p7_escala.assertion.1/.2,
//   process.overflow.5/.6), 3 TIMEOUT 300s (overflow.9/.10/.14). As 4 falhas
//   sao a escala sem faixa fisica (H3); ver run_cbmc_parallel.sh.
//
// A macro -Dfinal= strip 'final' qualifiers so CBMC 6.11 parser
// can handle the class definition.

#define private public
#define final
#include "VUBallistics.cpp"
#undef final
#undef private

extern "C" {
float nondet_float();
void __CPROVER_assume(int);
void __CPROVER_assert(int, const char*);
}


// external: VUBallistics fields now accessible via the define.
// NOTE: VuAudioDsp.cpp excluded — contains C++ (std::clamp, std::sqrt, etc.) that CBMC 6.11 parser cannot handle. P7 proof covers only VUBallistics::process() and output clamping to [minVu, maxVu].
// O que o exercicio achou de real: contrato implicito setMobility() antes de
// process(); e nao ha clamp superior em maxVu (overshoot cosmetico da agulha).

static void p7_escala() {
    float minVu = nondet_float();
    float maxVu = nondet_float();
    __CPROVER_assume(finitef(minVu) && finitef(maxVu));
    __CPROVER_assume(minVu < maxVu); // H3

    float target = nondet_float();
    __CPROVER_assume(finitef(target));
    __CPROVER_assume(target >= minVu && target <= maxVu);

    float dt = nondet_float();
    __CPROVER_assume(finitef(dt));
    __CPROVER_assume(dt >= 0.000001f && dt <= 0.050f); // H4/L1

    VUBallistics b(minVu);
    // CBMC 6.11 nao aplica NSDMI (freqPos_/dampPos_/freqNeg_/dampNeg_ ficam
    // nondet). setMobility e o contrato real de inicializacao (MainWindow).
    // Mobilidade fixa: sqrt/log10 nondet estoura o tempo do solver.
    b.setMobility(1.0f, 1.0f);
    b.value_ = nondet_float(); // inicial arbitrário
    __CPROVER_assume(finitef(b.value_));
    __CPROVER_assume(b.value_ >= minVu && b.value_ <= maxVu); // H0: inicial já no alcance
    b.velocity_ = 0.0f; // inicial em repouso (steady-state assumption)
    __CPROVER_assume(finitef(b.velocity_));

    float out = b.process(target, dt, minVu);
    __CPROVER_assert(finitef(out), "P7a: finito");
    __CPROVER_assert(out >= minVu && out <= maxVu,
                     "P7b: saida escala [minVu, maxVu]");
}

int main() {
    p7_escala();
    return 0;
}

// finitef shim: use builtins if available, else manual check
// CBMC defines __CPROVER_isfinite if builtin supported; fallback:
#ifdef __cplusplus
extern "C" {
#endif
bool finitef(float x) { return x >= -3.4028234663852886e+38f && x <= 3.4028234663852886e+38f; }
#ifdef __cplusplus
}
#endif
