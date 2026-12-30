# Plano formal de dívida técnica — escopo Linux

Data: 2026-12-30
Escopo: fontes compiladas no Linux (`AudioCapture_linux.cpp`, código comum, `CMakeLists.txt`). `AudioCapture_macos.cpp` e blocos `APPLE` do CMake ficam fora.

## Baseline e critérios de aceite

- Backup: `~/Projetos/analog_vu_meter-backup-20261230-023816.tar.gz`.
- Baseline de build: `build/` (Unix Makefiles, Release, libzip e PulseAudio encontrados).
- Baseline Lizard (`lizard src tests test_dsp.cpp -l cpp -C 10 -w`): 6 avisos — `AudioCapture::start` CCN 13, `idle_timeout_callback` CCN 11, `stream_read_callback` CCN 13, `sanitizeScaleTable` CCN 15, `parseScaleTable` CCN 12, `main` (test_dsp) CCN 11. Limiar estabelecido: CCN máximo 10, zero novos avisos.
- Grounding: todo achado aponta arquivo:linha/símbolo real; nada baseado em suposição.
- Métricas: complexidade Lizard, tamanho, resultado de testes, estática e sanidade de recursos.
- Severidade calibrada por impacto real: segurança/estabilidade > manutenção; code smell menor não vira crítico.
- CWE/princípios: vínculo lógico com linguagem e arquitetura.
- Preservação de comportamento: contratos, ranges e curvas válidas mantêm resultado; mudanças intencionais ficam cobertas por teste.
- Verificação: cada item tem ação e prova objetiva (teste, Lizard, build, ctest).

## Itens

### TD-01 — Loop de densificação sem limite (Alta, CWE-400/CWE-834)
- Local: `src/SkinManager.cpp:122` (`sanitizeScaleTable`).
- Ação: mover sanitização para `VUMeterScale.{h,cpp}`; limitar níveis a `[-60, 24]`, tabela a 4096 pontos, usar passo inteiro em dB e cair no default quando inválido.
- Verificação: `test_scale` com `1e30`, `2^24`, intervalo gigante, `NaN/inf`, tabela >4096; execução termina e retorna default/visível.

### TD-02 — Importador ZIP vaza handle e não é transacional (Alta, CWE-404/CWE-459)
- Local: `src/SkinImporter.cpp:80-130, 446-460, 480-540`.
- Ação: RAII para `zip_t`/`zip_file_t`; `QSaveFile` em `writeSkinJson` verificando escrita/commit; staging dentro de `skins/` e `rename` atômico só no sucesso; limpar staging em falha.
- Verificação: `test_skin_import` com ZIP que estoura orçamento (sem aumento de fds), erro de escrita, falha de cópia sem diretório parcial, import válido preservado.

### TD-03 — Recursos sem teto no ZIP e em imagens (Média, CWE-400/CWE-770)
- Local: `src/SkinImporter.cpp:168-182`; `src/SkinManager.cpp:169-181`; `src/SafePath.h:25-36`.
- Ação: máximo de 256 entradas; `QImageReader::size()` antes de decodificar (dimensão ≤ 8192, pixels ≤ 16 MiPixels); `resolvePathUnderDir` rejeita symlink que escape via `canonicalFilePath`.
- Verificação: testes com ZIP de muitas entradas, PNG declarado gigante e symlink para fora do skin dir.

### TD-04 — Calibração sem validação e referência de microfone (Média, CWE-20/CWE-670)
- Local: `src/SkinManager.cpp:61-76`; `src/MainWindow.cpp:44-64`; `src/AudioCapture_linux.cpp:462-477`.
- Ação: validar calibração (níveis em `[-60,24]`, `min < zero < max`, ângulos em `[-180,180]`, pivot finito/limitado, mobilidade `(0,10]`), fallback ao default; `setVuRange` exige `isfinite`; só ativar `referenceDbfsOverride` se houver escolha salva/CLI, preservando default `-0 dBFS` para microfone.
- Preservação: mobilidade continua apenas metadado validado; não altera a mola ANSI fixa (decisão registrada no projectmem de não mudar física). Perfis válidos atuais mantêm faixa.
- Verificação: testes de parsing JSON/INI e de cálculo do override; `setVuRange` rejeita inf/NaN.

### TD-05 — Troca de dispositivo bloqueia a GUI (Média)
- Local: `src/AudioCapture_linux.cpp:389-435`.
- Ação: `switchDevice` inicia assincronamente e retorna; polling via `QTimer` não bloqueante; sinal `deviceSwitchFinished(uid, ok, error)`; UI persiste device apenas após sucesso; timeout de 2 s permanece.
- Verificação: teste de compilação/smoke; ausência de `sleep_for` no caminho; falha/timeout reportado por sinal.

### TD-06 — Gate de testes ausente (Média, testabilidade)
- Local: `CMakeLists.txt:193-206`; `tests/`.
- Ação: `enable_testing()` + `add_test`; criar `tests/test_skin_import.cpp`; ligar os testes a `Qt6::Gui` e às fontes necessárias.
- Verificação: `ctest --test-dir build --output-on-failure` passa 3/3 (ou mais).

### TD-07 — Conversão de áudio com cast alinhado (Baixa, CWE-704)
- Local: `src/AudioCapture_linux.cpp:37-69` (`convertCaptureToFloat`).
- Ação: ler amostras com `std::memcpy` para variável local antes da conversão; bits/valores idênticos.
- Verificação: teste numérico de conversão via função extraída para header testável ou smoke build+test_dsp.

### TD-08 — Código morto/TODOs obsoletos (Baixa, manutenibilidade)
- Local: `src/VuAudioDsp.cpp:75-160`, `src/VuAudioDsp.h:13-19,21-51`, `src/VUMeterScale.h:9`, `src/VUMeterSkin.h:8`.
- Ação: remover `processInterleavedFloatAudioToVuDb`/`InSlices` sem chamadores (Linux/testes usam só `ToTargets`); atualizar TODOs. Campos de estado usados pelo backend macOS permanecem.
- Verificação: build completo + testes; Lizard sem aumento; grep sem referências.

## Fora de escopo nesta execução
- Reescrever parser INI para schema próprio (baixo ROI, risco de regressão em skins AIMP reais): mantido `QSettings` com leitura validada.
- Física de balística por mobilidade (decisão de produto registrada: mola ANSI fixa).


## Resultado final da execução

Data de fechamento: 2026-12-30.

- TD-01: concluído. Sanitização movida para `src/VUMeterScale.cpp`; testes de limites, NaN/infinito, tabela >4096 e densificação em `tests/test_scale.cpp`.
- TD-02: concluído. RAII para ZIP, `QSaveFile`, staging transacional, limpeza em falha de destino e falha forçada de cópia (`ANALOGVU_TEST_FAIL_COPY`) coberta em `tests/test_skin_import.cpp`.
- TD-03: concluído. Limite de 256 entradas, limite de dimensão/pixels antes do decode, rejeição de symlink; testes em `test_skin_import`, `test_scale` e `test_skin_manager`.
- TD-04: concluído. Validação de calibração JSON/INI, `setVuRange` finito, default de referência preservado por tipo de dispositivo; testes em `test_skin_import`, `test_dsp` e `test_audio_capture`.
- TD-05: concluído para o escopo verificável. Troca assíncrona com sinal e smoke test em `test_audio_capture`; ausência de `sleep_for` no caminho. Integração PulseAudio real/troca de dispositivo física não é determinística em CI.
- TD-06: concluído. `enable_testing()` e 5 testes CTest (`test_scale`, `test_dsp`, `test_skin_import`, `test_skin_manager`, `test_audio_capture`).
- TD-07: concluído. Conversão por `std::memcpy` para S32/S16.
- TD-08: concluído. Código morto e TODOs obsoletos removidos.

### Evidência final

- Lizard: `lizard src tests test_dsp.cpp -l cpp -C 10 -w` — 4 avisos, abaixo do baseline 6 e sem avisos novos/agravados: `AudioCapture::start` CCN 13, `idle_timeout_callback` CCN 11, `stream_read_callback` CCN 13, `test_dsp main` CCN 11.
- Build: `cmake -S . -B build && cmake --build build -j` — sem erros.
- Testes: `ctest --test-dir build --output-on-failure` — 5/5 passaram.
- Escopo: diff restrito a fontes Linux/comuns, testes, CMake, `.gitignore` e documentação do plano.

## Critérios finais
1. Lizard `src tests test_dsp.cpp -l cpp -C 10 -w`: nenhum novo aviso e `sanitizeScaleTable` ≤ 10 CCN; total de avisos ≤ baseline 6.
2. Build Release Linux sem erros.
3. `ctest` 100% verde.
4. `git diff` restrito ao escopo Linux + testes + documentos do plano.
