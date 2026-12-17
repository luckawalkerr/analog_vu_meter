------------------------- MODULE AudioCapture -------------------------
(***************************************************************************)
(* Ciclo de vida do AudioCapture Linux: start / stop / switchDevice.        *)
(*                                                                          *)
(* MAPEAMENTO (validacao manual — revisar ao mudar o codigo):               *)
(*   start()            AudioCapture_linux.cpp:79-131                       *)
(*   stop()             :133-161  (exchange -> quit -> join -> disconnect   *)
(*                                -> free -> streamState=0)                  *)
(*   switchDevice()     :163-216  (stop -> reset -> start -> polling 2s)    *)
(*   stream_state_cb    :538-556  (READY->1, FAILED->2)                     *)
(*   sink_info_cb       :558-...  (cria stream; guard if (stream_) return)  *)
(*   stream_read_cb     :480-536  (corre na PA thread)                      *)
(*   polling timeout    :191-210  (kStreamSetupTimeoutMs=2000, passo 10ms)  *)
(*                                                                          *)
(* HIPOTESES:                                                               *)
(*   - UI thread unica: switchDevice/Destroy nao sao reentrantes entre si   *)
(*     (mesma thread Qt; o polling de switchDevice bloqueia a UI).          *)
(*   - "callbacks correm na PA thread" = so habilitados com threadRunning.   *)
(*   - O modelo comeca com o app ja rodando (Init = stream vivo).           *)
(*                                                                          *)
(* PROPRIEDADES:                                                            *)
(*   I1  free/disconnect so apos join (ordem do teardown, sem UAF).         *)
(*   I2  no maximo um stream vivo (guard de sink_info_cb).                  *)
(*   I3  polling de switchDevice nunca ve stop parcial ou thread morta.     *)
(*   I4  nenhuma escrita da callback apos o join.                           *)
(*   I5  "returned" = sucesso de verdade (stream vivo, state=1).            *)
(*   Liveness  waiting sempre alcanca returned ou failed (timeout = 2s).    *)
(*                                                                          *)
(* Fora de escopo: falhas de alocacao do start em meio ao switch (mesmo    *)
(* caminho de erro do codigo, tratado por StartFailAsync), e caminhos de    *)
(* erro do sink_info_cb alem do FAIL do state callback.                     *)
(***************************************************************************)
EXTENDS Integers

CONSTANT MaxTicks  \* 2000ms / 10ms de passo do polling (:191-199)

VARIABLES
  running,       \* running_ (atomic bool)                :80, :134
  threadRunning, \* thread_ executando pa_mainloop_run     :122, :143
  streamState,   \* streamState_ 0|1|2                    :121, :543, :548
  stream,        \* stream_ none|live                     :585, :147
  stopStage,     \* progresso do stop(): idle|quit|joined|disconnected
  waitTicks,     \* polling restante de switchDevice
  phase,         \* idle|starting|waiting|stopping|returned|failed
  pendingStart,  \* stop em curso foi disparado por switchDevice
  created,       \* streams criados (sink_info_cb)
  disposed,      \* streams destruidos (stop :147-149)
  vuSeq,         \* escritas da stream_read_cb
  vuAtJoin      \* vuSeq no momento do join

vars == <<running, threadRunning, streamState, stream, stopStage, waitTicks,
          phase, pendingStart, created, disposed, vuSeq, vuAtJoin>>

TypeOK ==
  /\ running \in BOOLEAN
  /\ threadRunning \in BOOLEAN
  /\ streamState \in {0, 1, 2}
  /\ stream \in {"none", "live"}
  /\ stopStage \in {"idle", "quit", "joined", "disconnected"}
  /\ waitTicks \in 0..MaxTicks
  /\ phase \in {"idle", "starting", "waiting", "stopping", "returned", "failed"}
  /\ pendingStart \in BOOLEAN
  /\ created \in Nat /\ disposed \in Nat
  /\ vuSeq \in Nat /\ vuAtJoin \in Nat

\* Init: app rodando com stream vivo (estado apos boot).
Init ==
  /\ running = TRUE
  /\ threadRunning = TRUE
  /\ streamState = 1
  /\ stream = "live"
  /\ stopStage = "idle"
  /\ waitTicks = 0
  /\ phase = "idle"
  /\ pendingStart = FALSE
  /\ created = 1 /\ disposed = 0
  /\ vuSeq = 0 /\ vuAtJoin = 0

(***************************************************************************)
(* switchDevice (:163-216)                                                 *)
(***************************************************************************)

\* Inicio: stop() primeiro (:165). Se ja parado, stop() e no-op e start()
\* roda direto (:185).
SwitchReq ==
  /\ phase = "idle"
  /\ stopStage = "idle"
  /\ ~pendingStart
  /\ IF running
     THEN /\ running' = FALSE          \* stop(): exchange(false)  :134
          /\ stopStage' = "quit"       \* pa_mainloop_quit          :139
          /\ pendingStart' = TRUE
          /\ UNCHANGED <<threadRunning, streamState, stream, waitTicks,
                         phase, created, disposed, vuSeq, vuAtJoin>>
     ELSE /\ phase' = "starting"       \* stop() no-op -> start()   :185
          /\ pendingStart' = FALSE
          /\ UNCHANGED <<running, threadRunning, streamState, stream,
                         stopStage, waitTicks, created, disposed,
                         vuSeq, vuAtJoin>>

\* start() no switchDevice (:185): sucesso cria a thread e zera o state.
StartAsync ==
  /\ phase = "starting"
  /\ running' = TRUE                   \* running_.exchange(true)   :80
  /\ threadRunning' = TRUE             \* thread_ = std::thread     :122
  /\ streamState' = 0                  \* store(0) antes do spawn   :121
  /\ stream' = "none"
  /\ phase' = "waiting"
  /\ waitTicks' = MaxTicks             \* comeca o polling          :195
  /\ UNCHANGED <<stopStage, pendingStart, created, disposed, vuSeq, vuAtJoin>>

\* start() falhou (mainloop/context nulos): switchDevice retorna false
\* direto, sem polling (:185-187).
StartFailAsync ==
  /\ phase = "starting"
  /\ running' = FALSE
  /\ phase' = "failed"
  /\ UNCHANGED <<threadRunning, streamState, stream, stopStage, waitTicks,
                 pendingStart, created, disposed, vuSeq, vuAtJoin>>

\* Polling (:195-200): ainda pendente.
WaitPoll ==
  /\ phase = "waiting"
  /\ streamState = 0
  /\ waitTicks > 1
  /\ waitTicks' = waitTicks - 1
  /\ UNCHANGED <<running, threadRunning, streamState, stream, stopStage,
                 phase, pendingStart, created, disposed, vuSeq, vuAtJoin>>

\* Timeout (:202-209): state!=1 -> stop() + erro.
WaitTimeout ==
  /\ phase = "waiting"
  /\ streamState = 0
  /\ waitTicks = 1
  /\ running' = FALSE
  /\ stopStage' = "quit"
  /\ phase' = "stopping"
  /\ waitTicks' = 0
  /\ UNCHANGED <<threadRunning, streamState, stream, pendingStart,
                 created, disposed, vuSeq, vuAtJoin>>

\* Sucesso (:202, :212-215): state=1 -> retorna true, stream continua.
WaitDone ==
  /\ phase = "waiting"
  /\ streamState = 1
  /\ phase' = "returned"
  /\ UNCHANGED <<running, threadRunning, streamState, stream, stopStage,
                 waitTicks, pendingStart, created, disposed, vuSeq, vuAtJoin>>

\* state=2 (:202-209): stop() + erro.
WaitDoneFail ==
  /\ phase = "waiting"
  /\ streamState = 2
  /\ running' = FALSE
  /\ stopStage' = "quit"
  /\ phase' = "stopping"
  /\ UNCHANGED <<threadRunning, streamState, stream, pendingStart,
                 created, disposed, vuSeq, vuAtJoin>>

(***************************************************************************)
(* stop() (:133-161) — ordem exata do codigo                               *)
(***************************************************************************)

\* join (:142-144). A partir daqui nenhum callback corre.
StopJoin ==
  /\ stopStage = "quit"
  /\ threadRunning' = FALSE            \* thread_.join()
  /\ vuAtJoin' = vuSeq
  /\ stopStage' = "joined"
  /\ UNCHANGED <<running, streamState, stream, waitTicks, phase,
                 pendingStart, created, disposed, vuSeq>>

\* disconnect da stream (:146-150) — so apos join.
StopDisconnect ==
  /\ stopStage = "joined"
  /\ stream' = "none"
  /\ disposed' = disposed + 1
  /\ stopStage' = "disconnected"
  /\ UNCHANGED <<running, threadRunning, streamState, waitTicks, phase,
                 pendingStart, created, vuSeq, vuAtJoin>>

\* free do mainloop + streamState=0 (:156-160) — so apos join.
StopFree ==
  /\ stopStage = "disconnected"
  /\ streamState' = 0
  /\ stopStage' = "idle"
  /\ pendingStart' = FALSE
  /\ phase' = IF pendingStart THEN "starting"
              ELSE IF phase = "stopping" THEN "failed"
              ELSE "idle"
  /\ UNCHANGED <<running, threadRunning, stream, waitTicks, created,
                 disposed, vuSeq, vuAtJoin>>

\* Destruicao do app (destrutor :77 chama stop()). Apenas entre switches
\* (hipotese: UI thread unica).
Destroy ==
  /\ phase \in {"idle", "returned"}
  /\ running
  /\ stopStage = "idle"
  /\ ~pendingStart
  /\ running' = FALSE
  /\ stopStage' = "quit"
  /\ UNCHANGED <<threadRunning, streamState, stream, waitTicks, phase,
                 pendingStart, created, disposed, vuSeq, vuAtJoin>>

(***************************************************************************)
(* Callbacks da PA thread — habilitadas so com threadRunning               *)
(***************************************************************************)

StreamReadyCB ==
  /\ threadRunning
  /\ streamState = 0
  /\ streamState' = 1
  /\ UNCHANGED <<running, threadRunning, stream, stopStage, waitTicks, phase,
                 pendingStart, created, disposed, vuSeq, vuAtJoin>>

StreamFailCB ==
  /\ threadRunning
  /\ streamState = 0
  /\ streamState' = 2
  /\ UNCHANGED <<running, threadRunning, stream, stopStage, waitTicks, phase,
                 pendingStart, created, disposed, vuSeq, vuAtJoin>>

\* sink_info_cb cria a stream com guard if (self->stream_) return (:576-578).
StreamCreate ==
  /\ threadRunning
  /\ stream = "none"
  /\ stopStage = "idle"
  /\ stream' = "live"
  /\ created' = created + 1
  /\ UNCHANGED <<running, threadRunning, streamState, stopStage, waitTicks,
                 phase, pendingStart, disposed, vuSeq, vuAtJoin>>

\* stream_read_cb (:480-536): escreve leftVuDb_/rightVuDb_ na PA thread.
ReadCB ==
  /\ threadRunning
  /\ stream = "live"
  /\ streamState = 1
  /\ vuSeq' = vuSeq + 1
  /\ UNCHANGED <<running, threadRunning, streamState, stream, stopStage,
                 waitTicks, phase, pendingStart, created, disposed, vuAtJoin>>

(***************************************************************************)
(* Especificacao                                                            *)
(***************************************************************************)

Next ==
  \/ SwitchReq \/ StartAsync \/ StartFailAsync
  \/ WaitPoll \/ WaitTimeout \/ WaitDone \/ WaitDoneFail
  \/ StopJoin \/ StopDisconnect \/ StopFree \/ Destroy
  \/ StreamReadyCB \/ StreamFailCB \/ StreamCreate \/ ReadCB

Spec == Init /\ [][Next]_vars

(***************************************************************************)
(* Invariantes                                                              *)
(***************************************************************************)

\* I1: free/disconnect so depois do join (teardown sem UAF).
I1 == stopStage \in {"joined", "disconnected"} => ~threadRunning

\* I2: no maximo uma stream viva.
I2 == created - disposed <= 1

\* I3: polling nunca observa stop parcial ou thread morta.
I3 == phase = "waiting" => running /\ threadRunning /\ stopStage = "idle"

\* I4: escrita da callback so enquanto a PA thread viva.
I4 == vuSeq > vuAtJoin => threadRunning

\* I5: sucesso significa stream de verdade.
I5 == phase = "returned" => streamState = 1 /\ stream = "live"

\* I6: contadores consistentes com o enum da stream.
I6 == (stream = "live") <=> (created - disposed = 1)

(***************************************************************************)
(* Liveness: o polling de 2s sempre resolve                                *)
(***************************************************************************)

Liveness == [](phase = "waiting" ~> (phase = "returned" \/ phase = "failed"))

=============================================================================
