#!/usr/bin/env python3
"""P10 — estabilidade da integracao de VUBallistics::process.

Prova por derivada analitica + verificacao numerica de intervalo.

Modelo por sub-passo (VUBallistics.cpp:32-34), semi-implicit Euler:
    a_k   = w^2 * (target - x_k) - 2*z*w*v_k
    v_k+1 = v_k + h * a_k
    x_k+1 = x_k + h * v_k+1

Mapa linear no erro e = x - target (target fixo):
    e_k+1 = (1 - w^2 h^2) e_k + h(1 - 2 z w h) v_k
    v_k+1 = -w^2 h e_k         + (1 - 2 z w h)   v_k
    A = [[1 - w^2 h^2, h(1 - 2 z w h)], [-w^2 h, 1 - 2 z w h]]

    tr(A) = 2 - 2 z w h - w^2 h^2
    det(A) = 1 - 2 z w h          (fator comum cancela exatamente)

Estavel <=> raizes de det(A - lambda I) dentro do circulo unitario.
Criterio de Jury (grau 2): p(l) = l^2 - tr l + det
    |det| < 1,  1 - tr + det > 0,  1 + tr + det > 0.

Casos do codigo:
    subida:  f = 2.00 Hz, z = 0.81
    descida: f = 1.85 Hz, z = 0.92
    h = 0.005 s (maxStep), dt <= 0.050 s => <= 10 sub-passos.

Saida: PASS se Jury vale em todo o intervalo amostrado; exit != 0 caso
contrario. Anexar a saida como evidencia da Fase 3.
"""
import math
import sys

H = 0.005  # maxStep do codigo
CASES = [
    ("subida  (f=2.00, z=0.81)", 2.00, 0.81),
    ("descida (f=1.85, z=0.92)", 1.85, 0.92),
]
N_SAMPLES = 100_000
EPS = 1e-12


def jury(f_hz: float, z: float, h: float) -> tuple[float, float, float]:
    """Retorna (det, 1-tr+det, 1+tr+det) do polinomio caracteristico."""
    w = 2.0 * math.pi * f_hz
    w2 = w * w
    tr = 2.0 - 2.0 * z * w * h - w2 * h * h  # tr(A)
    det = 1.0 - 2.0 * z * w * h              # det(A) = 1 - 2 z w h
    return det, 1.0 - tr + det, 1.0 + tr + det


def main() -> int:
    failed = False
    print("P10 estabilidade — Jury sobre A (semi-implicit Euler, h=5ms)")
    for name, f_hz, z in CASES:
        w = 2.0 * math.pi * f_hz
        # limite superior teorico de h p/ |det|<1: 2 z w h < 2
        h_max_theory = 1.0 / (z * w)
        worst = (-math.inf, math.inf, math.inf)  # (|det|, c1, c2) maior |det|
        for i in range(N_SAMPLES + 1):
            # varre h em [1e-6, 0.005] para mostrar folga real
            h = 1e-6 + (H - 1e-6) * i / N_SAMPLES
            det, c1, c2 = jury(f_hz, z, h)
            if not (abs(det) < 1.0 - EPS and c1 > EPS and c2 > EPS):
                print(f"FAIL {name}: h={h:.6g} det={det!r} c1={c1!r} c2={c2!r}")
                failed = True
            if abs(det) > worst[0]:
                worst = (abs(det), c1, c2)
        status = "OK" if not failed else "FAIL"
        print(
            f"[{status}] {name}: h<=5ms | det|max={worst[0]:.6f} "
            f"(limite 1.0), c1={worst[1]:.6f}, c2={worst[2]:.6f}, "
            f"h_max teorico={h_max_theory*1000:.1f}ms >> 5ms usado"
        )

    # folga de passo: maior h em que Jury ainda vale (bissecao)
    print("\nfolga de h (bissec, Jury exato):")
    for name, f_hz, z in CASES:
        lo, hi = 1e-6, 1.0
        for _ in range(200):
            mid = (lo + hi) / 2
            det, c1, c2 = jury(f_hz, z, mid)
            if abs(det) < 1.0 - EPS and c1 > EPS and c2 > EPS:
                lo = mid
            else:
                hi = mid
        print(f"  {name}: h_estavel_ate={lo*1000:.2f}ms (usado 5.00ms, folga {lo/H:.1f}x)")

    print("\nRESULTADO:", "FAIL" if failed else "PASS")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
