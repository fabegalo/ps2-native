# Arquitetura técnica e contratos — M0

## Diretriz

**Decisões vigentes do mantenedor.** Aqui só o contrato e o estado; medições de ensaio ficam nas mensagens de commit e nas evidências locais.

- **21/12/2026 — um único compilador, o mesmo do x360-native (decisão do mantenedor).** Windows x64/ARM64 e Linux x64/ARM64 compilam jogos, runtime, launcher e ferramentas com `clang`/`clang++` (driver GNU, não clang-cl) e `lld` do LLVM oficial 23.1.7 fixado em `deps.lock.json` (`llvm`), instalado pelo configure em `out/dependencies/toolchains` e pelo launcher/ps2n nos dados do usuário; macOS usa o Apple clang do Xcode. No Windows o clang usa a ABI MSVC com STL, CRT e Windows SDK do Visual Studio Build Tools (como no x360-native); no Linux, a libstdc++ do sistema. MSVC `cl`, clang-cl e GCC foram removidos (`PS2N_COMPILER`, job MSVC do CI, build separado do SPU2 no ARM64, `msvc-link.py`); o CMake recusa outro compilador e os geradores Visual Studio. Regras de ponto flutuante iguais em todas as plataformas: `-ffp-contract=off -frounding-math`, sem fast-math. Árvores antigas (MSVC) não são reaproveitadas: configure uma árvore nova. Executáveis preparados por pacotes anteriores continuam usados até nova preparação.
- **16/12/2026 — clang-cl padrão no Windows x64 (substituída em 21/12/2026; histórico).** clang-cl do LLVM fixado no x64, MSVC opcional e no ARM64, GCC no Linux.
- **15/12/2026 — preparação integralmente offline (regra permanente do mantenedor).** Importar uma vez, preparar uma vez e jogar desde a primeira execução, em qualquer fase, caminho ou conteúdo. A preparação usa só os arquivos originais: análise estática, reconstrução de microprogramas, propagação de constantes, análise de fluxo de dados e, quando necessário, avaliação isolada das rotinas geradoras originais, sem iniciar uma partida. Vale para EE, IOP, VU0, VU1, overlays, XFF e qualquer outro componente. É proibido executar o jogo para descobrir ou treinar código (em segundo plano, isolado, automatizado, acelerado, headless ou com cartões e NVM temporários), exigir que o usuário jogue ou rejogue, esconder sessões de treino na preparação, depender de registros de partidas anteriores para compatibilidade e recompilar durante a partida. Execuções de jogo servem a testes, diagnóstico e validação, e seus registros nunca alimentam a preparação. Limitação técnica: investigar outras soluções e apresentar evidências antes de propor exceção. Substitui a "descoberta complementar automatizada" e os "overlays do EE capturados" das entradas anteriores; os caminhos que ainda capturam ou aprendem em sessão (`ps2n run` com `guest-load`, `vu/programs.txt`, entradas aprendidas no `config.toml`) são lacunas listadas em `docs/NEXT-TASK.md` até serem substituídos.
- **14/12/2026 — preparação AOT consolidada (aprovado pelo mantenedor).** A preparação deixa o jogo pronto sem sessões de jogo para treinar o recompilador. Microprogramas VU0/VU1 são descobertos no próprio executável e nos módulos xff2 do disco (pacotes MPG do VIF, VCALLMS e MSCAL imediatos, inícios após bit E, B e JR), com saltos que dão a volta na micro memória seguidos como o núcleo mascara o PC; um pacote sobre endereços que a cadeia já preencheu começa a próxima imagem (uploads guardados em sequência), e rotinas sem bit E chamadas por outros uploads entram com densidade de NOP dez vezes maior. Também começam programas o retorno de BAL/JALR e o alvo de JR/JALR por um VI recém-carregado de constante (`IADDIU vi, vi0, imm`), inclusive em outra imagem; a entrada assentada ali serve aos estados equivalentes em tempo. Cada entrada compilada guarda a faixa de bytes que seu código alcança, e só ela precisa coincidir com a micro memória: outro upload pode ter trocado o resto da região. Um salto por registrador só continua nos pontos de retorno do próprio programa quando a região inteira coincide; senão sai, e o runtime procura a entrada do alvo. O registro casa pelo conteúdo do par de entrada e chama o código com a base em execução, então uma rotina que o jogo copia para vários endereços usa a mesma tradução. Microcódigo guardado fora de pacotes MPG (bibliotecas de rotinas em `.text`/`.data`, das quais o jogo sobe rotinas residentes e copia corpos para os programas que monta sozinho, como no Killzone) é achado pelas palavras de NOP exatas das duas metades, que nem o código EE nem suas macros COP2 usam, e compilado de duas formas: a rotina inteira, a partir do início alinhado depois do padding zero, e o corpo sem o JR ou bit E que a encerra. O código compilado que passa do fim do que contém sai com `Exited`, e o runtime procura na hora o que vem depois; entre candidatas, a que confere mais bytes vem primeiro. Depois de um par deixado ao núcleo (XGKICK com PATH1 ocupado, bit D/T), o núcleo executa esse par e procura código compilado no seguinte, que é entrada. Quando nenhuma variante casa com o estado em voo, o núcleo aplica antes o stall do primeiro par, como `fastStep` faria, e procura de novo: um salto por registrador cuja delay slot carrega o registrador lido no destino chega assim assentado (Black em gameplay: 11,9 M → 2,05 M pares interpretados em 100 s, 0,026%). GoW sem registros de sessão: interpretado caiu de 681 M para 33 M pares em 100 s (4,34 G compilados, 0,76%). Os registros de sessão eram complemento; desde 15/12 são só diagnóstico. Uma entrada compilada em estado assentado também serve a estados que só têm escritas em voo (VF, VI, ACC, flags MAC/status/clip, backup de branch) que chegam antes da primeira leitura do código de entrada: equivalência provada offline (primeiro par que lê cada registrador), sem variante por estado. Estados que só aparecem em execução (saídas por salto de registrador e retomadas após o núcleo executar um par) não ganham variante própria: compilar variantes cruzadas para eles dobrou os blocos do Black e piorou a cobertura. O Browser compila os microprogramas de cada disco preparado para a sessão, como o lançamento direto. `play` só executa o que foi preparado do mesmo disco. IOP com AOT registrado avisa, sem esconder, ao interpretar código sem tradução. No EE, `ps2n run` não aprende entradas: um `missing-target` encerra a sessão com os endereços, como lacuna da preparação. Uma função substituída por stub ocupa o intervalo até o próximo início conhecido; os blocos desse intervalo que o fluxo do próprio stub não alcança, depois de uma transferência incondicional, delay slot e padding zerado, viram funções próprias. Com isso, recompilar sem nenhuma entrada aprendida cobre todas as já aprendidas: Super 1, Simpsons 7, Killzone 26 e SotC 845; Black e GoW não tinham nenhuma.
- **14/12/2026 — recompilador VU próprio (aprovado pelo mantenedor).** VU0 e VU1 executam microprogramas compilados offline por um recompilador do PS2Recomp, compartilhado entre as duas unidades e independente do PCSX2: decodificador próprio, grafo de fluxo, dependências por registrador e componente XYZW, registradores vivos, planejamento estático dos pipelines (FMAC, FDIV, EFU, IALU, flags MAC/status/clip, Q, P), IR VU e geração de C++ fino: fluxo, pipeline, operações inteiras, loads/stores e movimentos ficam no código gerado, e cada operação de ponto flutuante é uma chamada a kernels SSE (x64) e NEON (ARM64) do runtime, compilados uma vez, para a preparação de um jogo levar segundos e pouca memória (14/12: o código com a aritmética inline levava ~200 ms de compilação por par; o fino, ~1 ms). O bloco é identificado por unidade, conteúdo, PC de entrada e o estado dos pipelines que ele observa; endereços só são normalizados onde comprovadamente seguro. Tudo que não depende de dados é resolvido offline; flags só são materializadas onde observáveis; não há chamada ao interpretador por instrução. Eventos, interrupções, XGKICK/PATH1, bits E/M/D/T, delay slots, invalidação de microcódigo e os interlocks EE↔VU continuam pontos de saída explícitos. Microprogramas são descobertos no executável e nos uploads VIF MPG; código que a preparação não achou roda no núcleo escalar próprio (desde 15/12 o registro em execução é só diagnóstico, nunca entrada da preparação). O núcleo escalar é a referência diferencial; o microVU removido em 13/12 serve só como referência externa, e resultados de PS2 real decidem a fidelidade. Sem JIT, GameIndex, modos de clamp ou ajustes por jogo; Fidelity e Enhanced seguem separados. A migração do SPU2 fica suspensa até a VU recuperar o desempenho. Aceitação: a mesma cena pesada do Black contra a revisão anterior (metas 10, 20 e ~29–30 fps na velocidade original), depois GoW, SotC, Killzone, Simpsons e Super Bust.
- **13/12/2026 — microVU removido (decisão do mantenedor).** Execução pelo interpretador `vu_pcsx2` substituída em 14/12/2026 pelo recompilador VU próprio. O JIT microVU e o emissor x86 do PCSX2 saem do build, com a ligação `src/host/pcsx2_microvu*`, seus testes e os patches `patches/pcsx2/0001–0003`; isso substitui as entradas de 29/11 e 04/12 sobre VU1/VU0 pelo microVU. Em todos os hosts as microprogramas VU0/VU1 rodam no interpretador `vu_pcsx2` com os blocos AOT de VU1 e os pares VU0 preparados, como no ARM64; `PS2N_VU1_THREAD` continua escolhendo a thread da VU1. O desempenho em gameplay ainda não foi medido: os saves do Black não carregam no código gerado novo. O destino segue o VU AOT próprio em x64 e ARM64 sobre a ps2fp. A árvore PCSX2 travada fica só para o SPU2.
- **22/12/2026 — clamps da VU removidos, aritmética igual às medidas de console.** Conclui a etapa prevista em 13/12: a VU0/VU1 deixa de limitar operandos e resultados a FLT_MAX e usa a `ps2fp`, com expoente 255 como expoente comum. A soma mantém um bit de guarda do operando menor; a multiplicação perde o vai-um da coluna 15 da árvore de soma; DIV/SQRT usam dígitos SRT de radix 2 sem correção final; o EFU calcula suas séries nessas operações, na ordem de termos que reproduz o console. `include/ps2fp_simd.h` é a forma de quatro lanes, comum às macros COP2 e aos kernels da VU. A divisão de 1,0 e a raiz usam o resultado truncado do host mais o último dígito do SRT, calculado uma vez por mantissa e guardado em tabela (patch 0272); valem só no modo que a VU impõe ao host (truncar, DAZ). As medidas estão em `tests/data`: `ps2autotests` (`ee_fpu`, `triace`, `efu`) e as que TechBlackouTT publicou na [issue 197 do parallel-ps2](https://github.com/libretro/parallel-ps2/issues/197) com um SCPH-90001. As macros da VU0 no EE seguem os mesmos resultados de console (`vu0_macro/transfer`): VF0 é constante, CTC2 respeita as máscaras de STATUS, R, CMSAR e FBRST e inicia a VU1 ao gravar CMSAR1, e BC2 testa VBS1 do VPU-STAT. MAC e STATUS das macros só são calculados nos programas que os leem por CFC2, pelo núcleo da VU; uma microrrotina que leia flags deixadas por uma macro não conta como leitura. Seguem sem medida física: MADD/MSUB da VU quando o produto estoura, flags MAC/status com U e O, SQRT(-0) da VU, FTOI/ITOF, ABS de denormal e ILW com vários campos.
- **13/12/2026 — camada aritmética ps2fp (aprovado pelo mantenedor).** Uma camada própria (BSD) de ponto flutuante do PS2 no PS2Recomp, independente do PCSX2 e do microVU, compartilhada pelo FPU do EE, pelas macros COP2 e pela VU0/VU1, preservando as diferenças reais entre eles. A referência é escalar e em aritmética inteira: expoente 255 sem Inf/NaN, denormal como zero, saturação, arredondamento, overflow/underflow, ACC e flags MAC/status/clip/FCR31; o multiplicador também diverge com operandos normais. Os caminhos SIMD em x64 e ARM64 só entram com equivalência comprovada contra a referência, inclusive nas flags. Os clamps saem por operação, depois da validação; não há GameIndex nem precisão por jogo. O microVU fica temporariamente para execução e comparação; o objetivo final é o VU AOT próprio em x64 e ARM64, partindo do AOT ARM64 existente, sem outro runtime nem JIT. A referência física são resultados de PS2 real (ps2autotests, ISC, e ELFs próprios para hardware); `ps2float.c` (LGPL-3.0+) e o PR 12001 do PCSX2 servem só como referência de comportamento. Operações sem resultado físico ficam registradas como inconclusivas, e o desenvolvimento avança nas já comprovadas. O Black é o primeiro teste de integração (~29 fps no `fase3`), com outros jogos como regressão. Primeira etapa: `include/ps2fp.h` (patch 0262) bate com os 901 resultados de `tests/cpu/ee_fpu` e com a lista VU de F0bes (`ctest -R ps2fp`); a FPU do EE passa nos 6 testes `ee_fpu` gravados em hardware (antes 0/6); os caminhos rápidos do host (ADD/SUB com corte do operando menor, MUL com a perda de Booth, DIV/SQRT/RSQRT em double) dão o mesmo valor e as mesmas flags da referência (ADD/SUB/MUL no arredondamento para zero da thread EE, DIV/SQRT/RSQRT em qualquer modo). Macros COP2 usam a referência só nas lanes especiais. Inconclusivos até haver resultado físico (ELF em `tests/hardware/ps2fp`, comparado por `ps2n-ps2fp-tests --hardware-log`): corte da soma com diferença de expoente menor que 24, multiplicação com outros multiplicandos, arredondamento de DIV/SQRT/RSQRT, flags MAC/status da VU, U do FCR31 fora da divisão, FTOI/ITOF da VU e o ACC da VU.

- **13/12/2026 — savestate do runtime (aprovado pelo mantenedor).** Savestate dentro do runtime PS2Recomp, gravado só em ponto seguro: topo do escalonador do EE, thread VIF1/VU1 ociosa, GS descarregado e nenhuma continuação de host, RPC ou leitura de CD pendente (senão tenta na volta seguinte). Cobre o estado único do console: RAM, threads e registradores do EE, DMAC/VIF/timers, VU0/VU1, GS com VRAM, IPU, IOP inteiro (RAM, CPU, kernel, RPC) e SPU2; memory cards continuam nos arquivos. O arquivo é preso ao conteúdo do console (nome e SHA-256 do executável), não ao código gerado (14/12/2026): carregar exige que o build tenha código em todo ponto onde uma thread do EE retoma e que a RAM do estado contenha o código desse executável; estados do formato anterior (nome e hash da geração) migram por essa verificação, e o que falha é recusado mantendo o console em execução. Salvar e carregar por comando do launcher ou variável de ambiente, sem tecla nem controle. Descartados: dump do processo (não portátil, perde a GPU) e regravação de entradas desde o boot. Primeiro marco: salvar e carregar o Black na fase.

- **12/12/2026 — SIF EE ↔ IOP (decisão do mantenedor).** Executar também os serviços SIF originais do firmware e os tratadores dos módulos efetivamente carregados, por AOT validado, com DMA, interrupções e sincronização no estado único do console. Preservar a origem dos módulos e a conclusão real de comandos e RPC. Esta decisão amplia a de 15/11 sobre o transporte SIF e não certifica cobertura de firmware ou jogos.

- **12/12/2026 — apresentação, Enhanced e VU ARM64 (aprovado pelo mantenedor).** Apresentação direta opcional na GPU (`PS2N_GS_DIRECT=1`), com superfície Metal no macOS, preservando o estado único do GS e a captura pela CPU. Estender o Enhanced do paraLLEl-GS para texturas HD, SMAA, oclusão e nitidez opcionais, preservando HUD, Fidelity e lógica do jogo. Para VU em ARM64, preparar blocos AOT com NEON, com validação contra a referência do PCSX2 e invalidação por alteração do microcódigo. O microVU x64 permanece. A aprovação define o escopo, sem certificar execução em nenhum host.

  Em `PS2N_GS_MODE=enhanced`, `PS2N_GS_SSAA=1|2|4|8|16` seleciona amostras (padrão 4, saída até 2× por eixo). `PS2N_GS_SHARPEN` e `PS2N_GS_AO` aceitam de 0 a 1, `PS2N_GS_AO_RADIUS` de 1 a 16 e `PS2N_GS_SMAA=1` ativa padrões ortogonais com cobertura analítica. O filtro usa o Z de 24/32 bits e exclui blocos de 8×8 com sobreposição 2D. Exige um circuito progressivo com mapeamento conhecido. `PS2N_GS_TEXTURES` aponta para a pasta de PNGs do PCSX2 e habilita leitura de VRAM para sprites PSMCT32 opacos, inteiros, sem escala, de pelo menos 8×8. Efeitos e substituições vêm desligados. Para diagnóstico, `PS2N_GS_HITCH_LOG=1` registra até 256 amostras e `scripts/compare-gs-frames.py` compara capturas P6. Em ARM64, `PS2N_VU0_AOT=0` e `PS2N_VU1_AOT=0` desativam o despacho preparado de cada unidade.

- **09/12/2026 — dreno MFIFO na worker VIF1/VU1 (aprovado pelo mantenedor).** Com a worker ativa, os bytes que o MFIFO drena para VIF1 ou PATH3 entram na mesma fila, em ordem com os DMAs VIF1/GIF anteriores, em vez de o EE esperar a worker e executá-los inline. O END do dreno conclui (CHCR STR, D_STAT, handlers) só depois que a worker executa esses bytes, como um DMA VIF1. O EE espera a worker só onde há dependência real: registradores GIF/VIF1, VIF1 para memória e um novo kick MFIFO/D_CTRL enquanto um END aguarda conclusão. Com `PS2N_VU1_THREAD=0`, o MFIFO continua inline.

- **07/12/2026 — alpha Windows x64 (aprovado pelo mantenedor).** Distribuir o mesmo runtime pré-compilado, headers e ferramentas PS2Recomp como SDK relocável. O AOT reutiliza as funções CMake existentes e detecta MSVC/Windows SDK no destino; não há outro runtime, launcher ou supervisor. Fontes correspondentes e avisos acompanham o pacote. Compilar todo o runtime no primeiro uso foi a alternativa não escolhida.

- **06/12/2026 — MODLOAD no HLE IOP existente (aprovado pelo mantenedor).** Conectar `LoadStartModule(7)` ao carregador/executor de módulos existente, com argumentos, ID, resultado real da inicialização e erros preservados; atender `IsIllegalBootDevice(15)` conforme a verificação original de caminhos. Executar o `HDDLOAD` original para oferecer seu RPC, preservando o Browser e um único estado IOP. Executar todo o MODLOAD original por AOT era a alternativa e não foi a escolha aprovada; não substituir o servidor por uma resposta de sucesso fabricada.
- **05/12/2026 — NVM virtual persistente (aprovada pelo mantenedor).** Acrescentar um modo explícito que inicializa uma EEPROM virtual por identidade ROM/perfil, com layout e padrões regionais verificados, no estado persistente único do console. O Browser original continua AOT no mesmo PS2Recomp; os serviços MECHACON existentes fornecem leituras e gravações reais dessa EEPROM. Manter a importação validada de dumps originais, sem sobrescrevê-los ou reutilizar a NVM de outro modelo. Perfis e campos sem evidência continuam sem suporte explícito; a alternativa de exigir apenas dumps reais não foi escolhida.
- **05/12/2026 — VIF1/VU1 em thread por padrão.** O mantenedor definiu a worker VIF1/VU1 existente como padrão para todos os títulos, sem depender de variável no comando de abertura. `PS2N_VU1_THREAD=0` conserva o modo síncrono para diagnóstico. Permanecem a mesma memória, filas GIF/GS, conclusão real do DMA e sincronização EE/VU0/VU1; nenhuma política específica por jogo.
- **05/12/2026 — callbacks VBlank IOP.** Aprovado completar Register/ReleaseVblankHandler no HLE existente e entregar os callbacks originais pelo relógio/escalonador IOP único, preservando prioridade, argumento, GP, máscara/suspensão de interrupções, remoção e reset. XPADMAN/SIO2 continuam originais por AOT; executar também o serviço VBlank da ROM não foi a alternativa escolhida.
- **10/11/2026 — execução (substitui o runtime próprio descrito adiante).** PS2Recomp fixado em `deps.lock.json` pelo submódulo `external/ps2recomp`, com patches versionados e verificados por hash, no modelo ReXGlue do x360-native. `ps2xAnalyzer`/`ps2xRecomp` preparam cada jogo; `ps2_runtime`/`ps2xIOP` o executam (HLE de kernel/IOP, GS, SPU2, controles, memory cards). `ps2n prepare|run|play <disco>` extrai, gera `config.toml`, recompila, compila `ps2n-game-<id>` e executa; destinos ausentes viram `entry_points` e o jogo é recompilado. O launcher executa `ps2n play`. Patches: `scripts/apply-sdk-patches.ps1 [-Check|-Revert]`.
- **05/12/2026 — correção verificada de CLEARSPU.** Aprovado corrigir somente as duas instruções do laço que excede o buffer de `0xC00` bytes no módulo original SHA-256 `f4733f39970d05263b63677e39972cea28156d5cdcc1e2de12cb2110d7e1af03`: offsets `0xfc` (`24022ff0` → `24020bfc`) e `0x114` (`2442fff0` → `2442fffc`). Aplicar na cópia carregada/preparada com identidade e palavras de origem verificadas; manter ROM/NVM originais, execução nativa do restante, DMA/SPU2 reais e proteção AOT. HLE de CLEARSPU e reprodução de um layout MODLOAD específico não foram escolhidos para esta correção.
- **04/12/2026 — RPC NOWAIT pendente.** Aprovado executar chamadas NOWAIT aceitas pelo HLE no escalonador IOP existente e entregar a conclusão real pelo transporte SIF ao cliente EE. Manter buffers, ocupação, callback/GP e um token de chamada no estado privado; reset invalida respostas antigas. Não criar thread/runtime alternativo nem completar um servidor que permanece bloqueado; ampliar os clientes SIF originais por AOT não foi a alternativa escolhida para esta correção.
- **04/12/2026 — consulta de mídia CDVDMAN.** Aprovado atender `sceCdTrayReq(2)` no HLE CDVDMAN existente, consultando o estado do mesmo dispositivo e confirmando o S-command 0x05. Preservar o detector de mudança, validar o destino e manter abertura/fechamento e outros modos sem suporte explícitos. CDVDMAN original por AOT não foi selecionado para esta consulta.
- **04/12/2026 — leitura GS pelo DMA VIF1.** Aprovado conectar o DMA reverso à API de leitura do GS existente por `TransferState`, privado e pertencente à mesma memória. Um único GS fornece os bytes reais nos backends CPU/Vulkan; preservar FDR, MADR/QWC, espera por dados, interrupção de conclusão e ordenação das filas. Manter o layout público e o ciclo de vida do runtime; não criar GPU/VRAM alternativa nem concluir DMA sem transferir os dados disponíveis.
- **12/11/2026.** Recompilar a rotina original `sceIpuInit` em vez do HLE upstream de endereços fixos (corrompe a pilha do Simpsons). MFIFO e VIF parciais pertencem ao estado único de `PS2Memory`, processados pelo executor EE existente, sem worker extra nem mudança de layout público. O HLE IOP fornece o contrato USB de nenhum periférico conectado; `LGDEVW` continua executando o IRX original; USB/OHCI físico é lacuna explícita.
- **13/11/2026 — meta.** Consolidar um SDK PS2 equivalente ao ReXGlue sobre o PS2Recomp fixado, com os módulos e o ciclo de vida do x360-native. Módulos AOT EE/IOP registrados por identidade do conteúdo, com endereços relativos no loader, reutilizando traduções após relocação; não invalidar objetos EE sem mudança de conteúdo/contrato. Prioridade: Super Bust jogável com som e boa performance.
- **13/11/2026 — heap IOP.** Recompilar `sceSifInitIopHeap` original e atender seus RPCs no mesmo heap físico de sysmem/módulos/HLE, reutilizando blocos liberados.
- **13/11/2026 — Browser.** Preparar e iniciar o OSDSYS original da ROM0 pelo AOT, com recursos da mesma revisão e perfil/NVM correspondentes, no único runtime. Bootstrap IOP por HLE lendo a configuração original; BOOTEND só após conclusão real. O supervisor atenderá transições para jogos; reset integral de hardware não é pré-requisito.
- **15/11/2026 — cópias de código IOP pelo firmware.** Reutilizar traduções no registro AOT existente somente com origem em módulo verificado, intervalo e bytes conferidos, acompanhando as cópias feitas pelo código original. Preservar vetores/tratadores originais; não escolher HLE de exceções/interrupções nem interpretação para contornar uma tradução ausente.
- **15/11/2026 — callbacks pós-boot.** Completar `loadcore:20` no LOADCORE HLE existente, preservando função/GP/prioridade e execução ordenada dos callbacks originais após o bootstrap. EESYNC original publica BOOTEND; reset e falhas não podem antecipar conclusão. LOADCORE original por AOT não foi selecionado.
- **15/11/2026 — bootstrap IOP retomável.** Carga/inicialização dos módulos e callbacks de boot progridem no escalonador IOP existente, permitindo esperas pelo handshake EE/SIF no mesmo relógio. Preservar carregador, AOT, kernel HLE e runtime únicos; não substituir a dependência por sucesso imediato nem executar outro bootstrap/kernel.
- **15/11/2026 — inicialização EE-SIF.** Completar o HLE do kernel EE anunciando SIFINIT somente após RAM válida e DMA SIF0 real armado, uma vez por console; preservar a prontidão EE no reboot apenas do IOP. BOOTEND permanece produzido pelo EESYNC original.
- **15/11/2026 — protocolo RPC nativo.** Completar bind/call/end no bridge HLE existente, reutilizando servidores, buffers, filas e funções IOP AOT registrados; entregar respostas pelo SIF0 real. Preservar ausência de servidor, validação de pacotes e reset. Executar os handlers XSIFCMD originais por AOT não foi a alternativa selecionada.
- **13/11/2026 — áudio e vídeo.** SPU2: componente do PCSX2 (via `ext/kzspu2` do KillzoneRecomp) ligado ao mesmo IOP/relógio. Vídeo padrão: GS de CPU do PS2Recomp. O GS do PCSX2 foi aprovado e depois retirado pelo mantenedor após perdas repetidas de dispositivo; não repetir esse experimento como pré-requisito. paraLLEl-GS é um dispositivo Vulkan opcional (`PS2N_PARALLEL_GS`, OFF por padrão; `PS2N_GS_BACKEND=parallel`, `PS2N_GS_MODE=fidelity|enhanced`), sem troca silenciosa de renderer. Fidelidade/Enhanced são modos separados da API; D3D12 exige implementação própria no mesmo contrato.
- **14/11/2026 — SPU2 portável.** Um único SPU2 (kzspu2/PCSX2 fixados) compilado com MSVC, GCC e Clang nas seis plataformas (SSE4/AVX/AVX2 no MSVC x64, SSE4.1 no GCC/Clang x64, NEON no ARM64), com PCM bit-exato verificado por teste em todas. Saída pelo SDL3 do mesmo commit do ReXGlue: S16 estéreo 48 kHz sem conversão, fila ~43 ms com ritmo pelo relógio de áudio, underrun e descarte contados.
- **13/11/2026 — armazenamento.** Supervisor/launcher escolhem uma raiz persistente explícita por console, compartilhada entre Browser, jogos e modos GPU, com o HLE/formato atual. Diretórios existentes não são movidos, mesclados nem descartados automaticamente.
- **13/11/2026 — estrutura de desempenho e vídeo.** Três fases aprovadas: (1) GS em thread própria, com fila ordenada e espera apenas onde estado do GS é lido ou exposto; (2) paraLLEl-GS como GS padrão depois de corrigir a imagem, mantendo o GS de CPU como referência de testes; (3) microprogramas VU1 por AOT com cache por hash, no lugar do interpretador. Detalhes aprovados em 14/11: semântica do interpretador VU1 do PCSX2 (stalls/flags resolvidos na tradução); programa ausente roda interpretado com aviso e contador, é registrado por hash e traduzido no próximo `ps2n play`; código em `games/<id>/vu1/`, unidade própria no executável do jogo, sem recompilar o EE.
- **14/11/2026 — entrada SIO2.** Manter Pad2 e os drivers IOP originais por AOT; implementar SIO2, DMA e IRQ no mesmo IOP, conectados ao backend de entrada único do host. Não substituir esse caminho por HLE seletivo de Pad2/DBC nem criar estado de controles ou armazenamento paralelo.
- **14/11/2026 — memory card SIO2.** Manter também MC2_D original em AOT e implementar o cartão por SIO2, unificando a persistência com os serviços de arquivos existentes e preservando os saves. Não substituir MC2_D por HLE seletivo nem criar cartões independentes para cada fronteira.
- **29/11/2026 — PS2Recomp no topo do upstream.** Pilha de patches rebaseada no `main` do upstream (`ccc1655`); onde o upstream implementou o mesmo recurso (cadeia toSPR, raster paralelo do GS de CPU, `sceSifSetDmaIntr`, reserva de imagens com endereço fixo) usa-se o dele. O `IopSpu2` do upstream só atende sem backend; com o SPU2 do PCSX2 anexado este tem prioridade. SIO2, memory card, MagicGate e SECRMAN original continuam os nossos, com um só dispositivo e um só armazenamento: a anexação de cartão `.ps2` do `IopSio2` upstream foi retirada (patch 0116).
- **29/11/2026 — VU1 pelo microVU do PCSX2 (substituída em 13/12/2026; histórico).** Em x86-64 a VU1 roda no JIT microVU e no emissor x86 do PCSX2, compilados direto da árvore travada `external/pcsx2` (como o SPU2), atrás de `pcsx2vu1::run`; o XGKICK sai pelo mesmo PATH1. O microVU é dono do estado da VU1. O interpretador `vu_pcsx2` continua no ARM64 e como fallback forçado. Alternativas recusadas: copiar o microVU para a pilha do PS2Recomp, gerar SIMD no nosso AOT, VU1 em thread própria. Implementação atual: Windows x64/MSVC; os demais hosts mantêm o interpretador. O patch travado `patches/pcsx2/0001-enable-vu-debug-stops.patch` habilita o tratamento D-bit já presente no microVU; `0002-microvu-prefer-complete-program.patch` faz a busca de programa escolher, entre os que batem com a micro memória, o de mais código compilado, para que dois programas com o mesmo prefixo não se recompilem sem parar; `0003-microvu-vu0-waits-for-vu1-thread.patch` faz a VU0 esperar a thread VIF1/VU1 só quando acessa registradores da VU1, como no MTVU, em vez de a cada microprograma; as pontes VU0/VU1 preservam FBRST, a parada e a retomada. `PS2N_VU1_MICROVU=0` conserva o caminho interpretado.
- **14/11/2026 — autenticação do cartão.** Executar SECRMAN original em AOT do BIOS verificado SCPH-70004:GH-032-11 para atender MC2_D, completando CDVD/MechaCon conforme necessário; não substituir a autenticação por um retorno de sucesso fixo.
- **14/11/2026 — identidade MagicGate virtual.** Implementar o protocolo e a criptografia 3DES do par virtual MechaCon/cartão no runtime existente, com segredos próprios persistidos localmente e verificação efetiva dos desafios. Manter SECRMAN original e armazenamento único; conteúdo cifrado com a identidade de outro aparelho permanece explicitamente sem suporte.
- **15/11/2026 — módulos EE carregados pelo jogo (overlays, ex.: XFF do Shadow).** *Substituído pela regra de 15/12/2026: a captura em execução não pode alimentar a preparação; até a descoberta offline existir, é lacuna registrada.* Captura em execução: quando o jogo salta para código fora do registrado, as seções executáveis do módulo já relocado pelo carregador original são salvas por identidade de conteúdo e endereço, traduzidas pelo `ps2xRecomp` como módulo EE e ligadas ao reencontrar a mesma imagem na RAM. Instruções que o ligador do jogo reescreve depois (imports) leem o imediato da RAM. Funções do programa principal que o módulo importa (`STT_FUNC`/`SHN_ABS`) e ainda sem tradução viram entradas na mesma preparação, sem uma rodada de aprendizado por chamada. Parser offline e interpretador não foram escolhidos.
- **02/12/2026 — uma branch só (aprovado pelo mantenedor).** A `main` é a única linha; `engine/ps2native-core` e `migration/exoteric-runtime` ficam só nas tags `archive/*`. Por subsistema, ficam PS2Recomp (EE), microVU (VU1 x86-64, removido em 13/12/2026), paraLLEl-GS, SPU2 do PCSX2, ps2xIOP e o IPU atual; da engine vieram os campos VI de 4 bits do VU0 (0169), o sysmem de 256 bytes (0170) e a entrada DualShock 2 pelo SDL3 (aprovada em 17/11; 0171, `src/host/sdl_pad.cpp`, com raylib como reserva). Na validação de 03/12/2026, `scripts/run-ps2autotests.py` preparou e comparou os seis ELFs `cpu/ee` e o SIMD `funnel` fixados: 7/7 passaram no Windows x64 Release. FILEIO original da ROM e TTY no host atendem a saída dos ELFs sem disco (0172); o patch 0173 corrige o link dos branches likely, o alinhamento LQ/SQ e branches condicionais aninhados com primeiro destino estático. Outras combinações de saltos aninhados são recusadas explicitamente. O patch 0178 corrige MFSA/MTSA, mantendo em bits a representação interna do deslocamento de QFSRV; o teste público `funnel` deixou de apresentar 17 linhas divergentes.

- **04/12/2026 — VU0 pelo microVU (substituída em 13/12/2026; histórico).** Reutilizar também para microprogramas VU0 o microVU/JIT da mesma árvore PCSX2 travada, dentro do runtime PS2Recomp. O EE continua AOT; registrar e sincronizar o estado VU0 entre as chamadas e o EE, invalidar código modificado e preservar a coerência com a VU1. Validar regressões e a abertura/primeira cena do Simpsons. A alternativa de continuar apenas otimizando o interpretador ou criar outro AOT VU0 não foi selecionada para esta etapa.

**Estado implementado — patches 0010–0047 (13/11/2026).**

- IOP AOT (0024–0030): registro por conteúdo, emissor offline R3000A, verificação de relocação e do código em RAM, despacho paginado, IRX embutidos em ELF EE e API `ps2x_add_iop_aot_module`. Os IRX do Super inicializam sem instruções decodificadas; os do God passam pela preparação, sem execução certificada.
- EE (0031–0041): tabela de funções compacta e preparação incremental por hash de entradas; módulos EE planos por console (`ps2x_add_ee_aot_module`); ExecPS2 para imagem preparada e verificada; LoadExecPS2 para os outros programas do disco, preparados com o jogo; recusa explícita de LoadExecPS2/ExecPS2 não preparados; handshake SIF nativo; grupos unity estáveis.
- BIOS: `ps2n prepare-bios|bios <ROM0> <perfil> <NVM>` valida revisão/perfil/NVM, captura e verifica o OSDSYS descompactado e o executa. Chega a `SifIopSync` (RESET `rom0:UDNL rom0:OSDCNF`) aguardando BOOTEND, sem comandos GS: **não há tela do Browser**.
- GS CPU (0042–0044): conversão única para circuitos idênticos e pipeline de pixel inline no MSVC Release; ganho modesto.
- paraLLEl-GS (0046–0047): testes Vulkan sintéticos passam na RTX 4070; no Super a VRAM ainda diverge do GS de CPU (11–12 de 16 blocos de 256 KiB iguais em vsync 127/239). Experimental.
- SPU2 (0022): PCM não silencioso pelo RSPU2DRV original, sem descarte com backpressure na fila existente.
- Memory card (0045): falha de `fflush` em `sceMcWrite` agora retorna erro.
- GS (0048–0049): endereçamento de textura de sprite por coluna/linha (VRAM sintética idêntica) e GS em thread própria (`PS2N_GS_SYNC=1` mantém o controle síncrono). Na cena pesada do Super, 12,9 s → 8,0 s de host nos segundos IOP 27–33; do segundo 30 em diante, tempo real.

- GIF PATH3 (0058): fluxo contínuo entre DMAs; tag sem payload aguarda a próxima transferência (o `sceGsExecLoadImage` envia cabeçalho e imagem separados). No Super os uploads chegam inteiros e o GS de CPU mostra telas legais, logos, título, menu e partida 1P corretos; a VRAM do paraLLEl-GS iguala a do CPU (16/16 blocos em vsync 127).

**Lacunas abertas.** Super: entrada pelo teclado leva do título à partida; abertura quase em tempo real, partida ~62% da velocidade original (hipótese: FINISH drena a fila do GS e o EE espera o raster de CPU, ~6 ms por sprite de tela cheia), com underrun de áudio proporcional. paraLLEl-GS: telas iniciais pretas no scanout e perda de dispositivo Vulkan após leituras local→host com PSM não reconhecido. God of War bloqueia no índice de recursos; Killzone teve a compilação interrompida. Raiz persistente compartilhada, VU AOT, overlays EE, D3D12 e as demais plataformas continuam pendentes.

Uma base C++20 compartilhada para Windows x64/ARM64, Linux x64/ARM64 (inclui Steam Deck) e macOS Intel/Apple Silicon. Em 07/11/2026, o mantenedor validou a migração gradual para os sete componentes do x360-native: launcher de gerenciamento; conteúdo/catálogo; preparação e execução nativa/AOT; runtime de compatibilidade com HLE explícita; GPU Original/Native; sistema original e jogos; supervisor de sessões e adaptadores de plataforma.

A preparação produz artefatos AOT verificados e reutilizáveis para EE/R5900, IOP/R3000A e VU0/VU1, com identidade, relocação e invalidação. Em 07/11/2026 o mantenedor determinou a remoção completa dos interpretadores, mantendo a arquitetura comum do x360-native. Launcher, CLIs e testes usam agora o mesmo `ps2n_core` AOT/nativo; `ps2n_core_native` é apenas um alias de compatibilidade, não outro runtime. Código sem tradução válida para e informa o artefato faltante. Não há fallback interpretado nem JIT. Fixtures sintéticas de regressão usam palavras constantes compiladas, não um decodificador executável alternativo. Contadores legados de interpretação permanecem para compatibilidade diagnóstica e devem ficar em zero.

Os executáveis/checkpoints históricos em `out/` são evidência preservada; não demonstram o comportamento deste build. O menu anteriormente medido em 7,92–8,91 FPS usava o caminho híbrido antigo. Traduções EE, IOP e VU necessárias devem estar ligadas antes de certificar novamente esse percurso no executável atual.

A **BIOS/Browser original, System Configuration e Memory Card continuam obrigatórios**, como a dashboard original no x360-native. Sua interface deve executar código original traduzido e usar recursos da revisão correspondente. HLE pode fornecer kernel, syscalls e serviços IOP; não autoriza telas inventadas, sucesso falso ou efeitos convidados omitidos. Não é necessário executar cada instrução do kernel original para executar a interface original. GS, DMA, SPU2, controles, memória e temporização continuam no núcleo compartilhado.

A opção validada é híbrida e seletiva: definir contratos de syscalls/kernel, threads/eventos e serviços IOP de arquivos, CDVD, entrada, áudio e armazenamento, substituindo cada serviço somente com equivalência demonstrada. HLE e firmware usam o mesmo `EEState`, `Memory`, IOP, dispositivos, relógios, buffers e persistência. Firmware integral reutiliza o diagnóstico, mas exige maior cobertura de hardware; HLE abrangente reduz essa dependência e aumenta os contratos a validar. Não há HLE completa implementada ou seleção de serviços específicos certificada por esta decisão.

A sessão HLE assistida deve ser identificada separadamente do reset de hardware e dos checkpoints experimentais. BIOS e jogos são alvos do produto; concluir o boot de hardware não deve bloquear trabalho independente no caminho de um jogo. Original e Native compartilham estado e contratos GS; aprimoramentos exigem equivalência de efeitos, lógica e temporização. Esta diretriz define o contrato exigido, não certifica que a implementação já o cumpra.

## Implementação e migração

### Fluxo obrigatório aprovado pelo mantenedor — 07/11/2026

O fluxo de produto é **Importar ISO → Preparar → Jogar**, pelo launcher:

1. Identificar automaticamente o ELF principal (`BOOT2`), módulos IRX,
   código EE/IOP/VU, dependências e recursos, preservando os originais.
2. Analisar e descobrir automaticamente o código e seus destinos de execução.
3. Usar PS2Recomp como SDK-base, no mesmo papel do ReXGlue no x360-native,
   para AOT genérico de R5900, IOP e VU0/VU1 para C++ nativo.
4. Compilar e manter cache por SHA-256, reutilizando artefatos verificados,
   recompilando apenas o que mudou e suas dependências invalidadas, sem
   duplicações desnecessárias.
5. Executar no PS2Runtime central com HLE, integrando os componentes próprios
   superiores no mesmo estado do console, através de GS Original ou Native.

A preparação é automática e universal como mecanismo: não exige ports nem
criação manual de um projeto AOT por título. Isso não garante compatibilidade
com qualquer jogo. Quando a análise não comprovar um destino de execução,
deve informar a limitação; não pode inventar código, sucesso ou recorrer a
interpretação em produção, inclusive para IOP e VU.

HLE atende aos serviços necessários sem depender da execução integral da
BIOS, preservando o Browser do PS2 e sua interface autêntica. A diferença
entre os consoles fica nas instruções, serviços e hardware específicos,
dentro dos mesmos módulos, fronteiras e ciclo de vida do x360-native.
Este contrato orienta a migração; as lacunas de implementação descritas
abaixo continuam explícitas e não representam o fluxo completo funcionando.

### Estado da integração

Em 06/12/2026, o mantenedor validou concentrar boot, inserção/remoção de mídia e RESET no supervisor da sessão PS2Recomp existente, com um único PS2Runtime e os dispositivos atuais. Preparar módulos AOT verificados antes de usá-los; preservar OSDSYS original, execução direta alternativa e estado persistente. Troca de processo por transição e retorno automático ao Browser não foram selecionados.

Na mesma data, validou completar `sceCdReadKey` no HLE CDVD existente, usando os dados verificáveis da imagem autorizada e preservando a verificação do OSDSYS. Ampliar o hardware de comandos, interrupções e DMA para essa operação do driver original era a alternativa e não foi a escolha selecionada.

Também validou completar o percurso de leitura de setores pelo CDVD/DMA3 e interrupções existentes, reutilizando a mesma mídia do HLE, para preservar os acessos do driver original a `SYSTEM.CNF` e aos executáveis.

Em 09/11/2026, o mantenedor validou o SPU2 nativo no SDK, reaproveitando estado e síntese existentes, com drivers IRX AOT, RAM/vozes/relógio únicos e integração ao IRQ/DMA do console. LIBSD HLE não foi selecionada; o tocador VAG do SDK não substitui o dispositivo.

Em 10/11/2026, o mantenedor validou substituir o executor IOP local por AOT no próprio SDK, derivado da semântica upstream. A migração preserva memória/dispositivos/relógio únicos, delay slots, exceções e invalidação de código, sem interpretador. A implementação local só sai quando o substituto correspondente estiver ligado e validado; mover o executor antigo para um patch não satisfaz esta decisão.

O patch `0016` implementa esse executor em `native/iop_cpu.h`, derivado de `ps2xIOP/src/emulator/core/iop_cpu.cpp`. `iop_ops.hpp` fica restrito à identidade da instrução e à chamada AOT; o switch e os auxiliares aritméticos locais foram removidos. Registradores e barramento continuam canônicos, com observações temporárias de conhecimento/proveniência. Regressões nativas cobrem ADDIU parcial, traps/EPC/BD, alinhamento, multiplicação/divisão e JALR para `$zero`, além de IOP/SPU2 e serviços HLE. Isso não certifica o Super ou os demais caminhos ainda locais do EE/GPU.

Direção determinada pelo mantenedor em 09/11/2026: seguir a integração do
x360-native, consumindo o PS2Recomp como implementação de recompilação,
runtime e serviços, com correções genéricas em patches reproduzíveis do SDK
fixado em `deps.lock.json`. O projeto mantém as camadas de produto e os
adaptadores de integração/host; implementações locais concorrentes não devem
substituir o SDK. Apenas transferir código local para um patch não realiza
essa migração. Permanecem obrigatórios AOT offline, estado único do console,
interface original e os contratos comuns Original/Native.

O estado atual ainda não atende a essa direção: `0004-native-aot-emission`
seleciona o emissor local e `src/ps2recomp_runtime.cpp` executa por
`run_ee_boot`; FPU e SPU2 locais originam os bloqueios comerciais registrados.
O mantenedor autorizou iniciar a correção após preservar o trabalho existente
em commit. O primeiro incremento consome a emissão original do SDK para
ADD/SUB/MUL/DIV/SQRT escalares e operações do acumulador sobre uma vista dos
registros canônicos, sem cópia de contexto. O patch
`0009` expõe as operações escalares existentes sem dependência de SIMD e
corrige SQRT.S para ler FT; `0010` isola declarações do backend integrado
para preservar a compilação da saída padrão do SDK. A sessão HLE também
usa essa aritmética no despacho existente; dados de origem desconhecidos
continuam recusados. Isso substitui as provas numéricas locais nesse caminho,
mas não certifica precisão física da FPU do SDK ou compatibilidade comercial.
As permutações PEXEW/PROT3W também usam o emissor do SDK sem depender do
decodificador local, com correção da ordem das palavras no SDK. MOVZ/MOVN usam
o emissor do SDK com a correção low-64 do patch 06 de gow-native-pc e preservam
os certificados e bits desconhecidos dos registradores canônicos. O dispositivo
SPU2 do SDK possui o estado único e a síntese ADPCM/ADSR; latches, integração
DMA/IRQ e avanço do relógio continuam conectados pelo IOP existente. Isso é
uma migração parcial: efeitos audíveis ainda não implementados continuam
recusados. A configuração ESA/EEA é consumida na borda de síntese. Com ESA/EEA desconhecida, somente ganhos de efeitos zero, IRQs desligadas e ausência de transferências permitem avançar, invalidando a cada borda o conhecimento de toda a RAM potencialmente alterada; nenhum valor de registrador ou byte zero é inventado.
Metadados `discovery` são publicados como objeto; recibos antigos com esse
campo em formato de array refazem a descoberta preservando o binário verificado.
A descoberta permite os limites existentes de 64 módulos IOP e 8 regiões EE,
sem o antigo corte intermediário de 25 tentativas. O lock do preparador usa
posse do sistema operacional, liberada ao encerrar o processo, inclusive por
cancelamento forçado; a presença do arquivo de lock não indica posse ativa.
Inteiros, demais operações FPU, VU, dispositivos e o laço `run_ee_boot` ainda precisam migrar para
as implementações/contratos do SDK. As decisões abaixo documentam a integração
anterior e continuam descrevendo os componentes ainda não substituídos.

Decisão do mantenedor em 08/11/2026: substituir o kernel HLE derivado local
pelo HLE e escalonador compilados diretamente do PS2Recomp fixado. Adaptar
somente interfaces ao estado único e ao despacho AOT; remover `third_party`
após migrar seus consumidores e preservar licenças/créditos. A migração
ainda está em implementação e não certifica execução comercial.

Decisão do mantenedor em 07/11/2026: PS2Recomp é o SDK central, com revisão
fixada em `deps.lock.json`. `PS2Runtime` será o núcleo principal e proprietário
do estado único do console. Os componentes próprios de AOT EE/IOP/VU,
hardware/DMA, GS Vulkan/D3D12 e checkpoints serão integrados nesse núcleo;
o runtime antigo completo fica temporariamente isolado para comparação.
A execução principal permanece AOT, sem fallback interpretado. A autorização
de interpretação exclusivamente para validação não introduz esse executor.

Primeiro incremento: o build consome `ps2xAnalyzer` e `ps2xRecomp` na revisão
fixada, com dependências verificadas e patches reproduzíveis em
`patches/ps2recomp`. Reutiliza-se um checkout via `PS2N_PS2RECOMP_SOURCE_DIR`
(o submódulo reutiliza `out/ps2recomp-reference`). Em uma cópia nova, executar
`git submodule update --init out/ps2recomp-reference` e aplicar os patches
listados em `deps.lock.json`, na ordem; o CMake recusa revisão/patch incompatível.
`ps2n-dev prepare-sdk <ELF|ISO> <diretório> [--disc]` valida a entrada com
os parsers existentes, analisa e gera C++ pelo SDK, sem adotar automaticamente
patches, funções omitidas ou stubs sugeridos pelo analisador. A identidade
inclui entrada, lock do SDK e hashes das saídas para reutilização verificada.
Em 08/11/2026, o mantenedor validou um backend integrado exclusivo na classe
`PS2Runtime` do SDK (`PS2N_SDK_NATIVE_BACKEND`). Ele possui EE, memória,
NVM e a ligação ao kernel HLE do SDK; supervisor, launcher e CLIs usam referências a
esse estado. IOP/VU AOT, hardware/DMA, GS, áudio e controles permanecem nos
componentes existentes dentro da memória compartilhada. O backend standalone
do SDK não é ligado a esse executável. Os checkpoints mantêm os campos atuais;
o contrato do SDK e seu lock participam da identidade de runtime.

No perfil AOT, `R5900Context` é um alias do `ExecutionContext`
existente, que referencia EE e memória canônicos. Nas fontes do kernel SDK,
o contexto usa snapshots `EEState` do escalonador; COP0, relógios e dispositivos
continuam globais ao console, preservados pelas interfaces de troca de contexto. Orçamento e observação
usam o despachante AOT comum; os relógios continuam únicos.
O emissor do SDK usa as instruções que ele decodificou e o emissor nativo
compartilhado do projeto, preservando guards por instrução, delay slots,
exceções e invalidação. A saída standalone fica isolada por perfil de compilação.
Os campos `PS2N_ELF_AOT_SOURCE` e `PS2N_SESSION_AOT_SOURCE` também aceitam
`<preparação>/sdk-prepare.json`; o CMake verifica SDK, backend e todas as saídas
antes de compilar, sem copiar traduções. O recibo inclui a identidade do backend
local e `runtime_ready=false`: geração de fontes não certifica binário, cobertura
ou execução de Browser/jogos. Instruções sem tradução seguem a preparação
parcial estrita validada abaixo. Serviços upstream
restantes ainda exigem adaptação.
O interpretador e a memória privados de `ps2xIOP` não estão ligados;
carregamento/relocação IRX e serviços RPC precisam usar AOT IOP antes de
habilitar esse caminho. GPU e checkpoints atuais permanecem preservados.

Em 08/11/2026, o mantenedor validou módulos AOT carregáveis no PS2Runtime
existente para o fluxo Importar → Preparar → Jogar. A preparação deve compilar
offline e manter cache por hash, validando ABI, revisão e invalidação antes
do carregamento. O módulo não possui outro runtime nem estado de console;
usa HLE, EE/memória e dispositivos da sessão existente. Recompilar o launcher
por conteúdo ou criar outro processo de execução não são as opções escolhidas.
Esta decisão não certifica compatibilidade comercial nem módulos já implementados.

Também em 08/11/2026, o mantenedor validou preparação AOT parcial com recusa
estrita. O SDK lista PCs/palavras sem tradução no recibo e não os registra
como código nativo: o bloco retorna antes da lacuna e o despachante para nesse
PC, sem executar, pular ou interpretar a instrução ausente. Instruções válidas
posteriores podem estar traduzidas, mas não autorizam atravessar a lacuna.
Hashes e ABI continuam obrigatórios; preparação parcial não certifica execução.
Fontes traduzidas usam identidade de conteúdo/SDK/emissor; binários acrescentam
ABI, headers e configuração do compilador. Serviços importados da biblioteca
compartilhada podem evoluir sem recompilar o código do jogo quando esses
contratos permanecem iguais. Checkpoints conservam sua identidade de runtime.
As fontes nativas do SDK reutilizam as partições por endereço e o manifesto
verificado `.sources` do emissor AOT comum.

Após nova validação do mantenedor em 07/11/2026, o kernel HLE do PS2Recomp
foi inicialmente adaptado localmente; a migração direta aprovada acima
substitui essa versão, com GPL e créditos em `licenses/PS2Recomp` preservados
(ver `LICENSE-DECISION.md`). `HleKernel` conecta os serviços ao despacho comum
AOT/nativo e à mesma instância de EE/memória. `ps2n-run --hle` / `ps2n-run-native --hle`
e `SessionSupervisor::prepare_hle_elf` iniciam uma sessão assistida explícita,
com acesso COP1/COP2 habilitado pelo ambiente HLE. O reset original e o
diagnóstico bare-metal mantêm seus próprios estados e não ativam HLE.

Em 08/11/2026, o mantenedor validou ampliar o HLE seletivo no runtime
compartilhado para alcançar os menus de Shadow of the Colossus e God of War,
com serviços reais e testes, preservando código original e execução AOT.

A cobertura inicial inclui criação/início/saída/prioridade/espera de threads,
semáforos e eventos, SetupThread, SetupHeap/EndOfHeap, GetMemorySize e FlushCache
(com writeback/invalidação no modelo compartilhado), além do registro e execução
AOT de handlers via SetSyscall, com retorno ao chamador e chamada recursiva ao
serviço original. O registro de handlers usa a própria tabela da sessão HLE
em RAM reservada, sem um segundo mapa de endereços no host. Esse layout HLE
não é apresentado como o kernel de uma revisão de BIOS.
SIF SetReg/GetReg usa registradores físicos existentes e três registradores
de software na mesma RAM; SetDChain arma o canal real. SetDma valida o lote
antes de publicar tags e usa os motores SIF/DMA existentes, sem completar
transferências por antecipação. DMA Stat consulta o estado efetivo do canal.
Callbacks DMA nativos preservam contexto/GP/SP, ordem e máscaras; o ponteiro
opcional de contexto salvo continua desconhecido e seu consumo é recusado.
O escalonador do SDK também observa prazos em ciclos durante o AOT, incluindo
alarmes em laços sem syscalls; o retorno nativo de uma thread torna-a dormente.
As interfaces de inicialização publicam os argumentos `BOOT2` no ABI `sargs`,
habilitam o DMAC real, estabelecem VIF MODE e conectam o perfil NTSC/FIELD inicial
do SDK ao GS e às bordas compartilhadas de EE/IOP. VBlank alimenta os eventos,
flags e contadores do escalonador original; alarmes podem acordar a única thread
em espera, com avanço até o próximo evento físico e limite explícito de um segundo
de tempo guest por espera nativa. Máscaras de IRQ pertencem aos controladores
físicos, inclusive após escrita MMIO. O reset de hardware não herda
esse perfil de compatibilidade; o soft reset GS restaura o perfil da sessão HLE.
O perfil também aplica os contextos e latches iniciais de `GS::reset()` do SDK,
seu armazenamento integral de SMODE2 e a VRAM zerada de `PS2Memory::initialize()`
somente no início; soft reset preserva a VRAM e a contagem de pixels enviados.
O teste headless de God of War USA (`ec9397d2…`) em 08/11/2026 alcançou o texto
de apresentação da Sony em 19.728.260 instruções AOT, sem intérprete. Parou no bind
RPC `0x80000593`. A integração seguinte carrega CDVDMAN e CDVDFSV originais da
BIOS/IOPRP pelo loader do SDK e prepara seus intervalos executáveis em AOT.
Exports originais têm precedência sobre HLE; o transporte SIF consulta o registro
RPC do próprio SDK, executa seu handler nativo e devolve os bytes por SIF0 físico.
O teste comercial passou desse bind e executou o reboot IOPRP com as novas
traduções. RTC é fornecido pelo host (runner também aceita epoch explícito);
perfil/NVM validados chegam ao IOP, sem deduzir MECHACON da BIOS. Com
SCPH-70004:GH-032-32 e a NVM validada do conjunto, a descoberta alcançou GetToc
DVD-9. Os dois PVDs confirmam layer0=2.080.544 e 4.161.520 setores totais;
OTP/PTP não é comprovado pela ISO. O mantenedor autorizou o teste diagnóstico
OTP dessa geometria, que permanece explícita, sem padrão por título.
O RPC usa sua thread/fila original do SDK para suspender/retomar waits; IRQs
físicas alcançam o intrman original. O próximo bloqueio comprovado era thbase:35:
upstream retorna zero em SetAlarm/iSetAlarm/CancelAlarm/iCancelAlarm sem serviço.
O mantenedor validou em 08/11/2026 completar esses quatro serviços no próprio
kernel do SDK, em patch versionado, com callbacks AOT e o relógio/escalonador
únicos, sem kernel paralelo. Os quatro serviços foram implementados e os testes
nativos cobrem repetição, cancelamento e IRQ mascarada. DMACMAN original substitui
o dispatcher sem DMA do SDK; MODLOAD/LOADFILE originais também entram pelo loader
do SDK em AOT. A descoberta comercial em 09/11/2026 passou dos RPCs CDVD e LOADFILE
e parou em `ioman:4` (Open): o IopIoman upstream só oferece AddDrv/DelDrv. Em
09/11/2026 o mantenedor validou completar Open/Close/Read/Lseek no próprio SDK,
chamando os drivers originais em AOT e mantendo memória/kernel únicos.
Essas operações passaram nos testes de ABI/erros e Read bloqueante na thread
original; o adaptador de strings valida até NUL sem exigir todo o limite de strlen.
EnableIntr/DisableIntr de DMA agora usam DICR/I_MASK físicos e entregam IRQ35 em
AOT; a recepção SIF é reconhecida antes de um RPC bloquear, sem antecipar sua resposta.
O jogo passou da espera de CDVD, leu setores do IRX e parou em `loadcore:22`
(ProbeExecutableObject), ainda ausente no SDK.
O mantenedor validou completar no SDK a análise/carregamento de IRX, o vínculo
de imports e o registro de módulos, reutilizando o loader e o catálogo existentes,
sem outro loader ou estado de console. Essa cobertura passou nos testes nativos;
o carregamento comercial avançou até a inicialização MemoryCard via SIO2/DMA,
cuja temporização ainda não está validada. Em 09/11/2026, o mantenedor aprovou
usar o MCSERV HLE existente do PS2Recomp para MCMAN/MCSERV, adaptando transporte
e armazenamento à sessão única, preservando saves e erros. A integração está
validada sinteticamente com leitura/gravação/persistência, diretórios paginados
e RPC IOP/EE distintos. No GOW, MCMAN ativou o backend; a execução avançou de
6.913.046 para 7.096.617 ciclos IOP e parou no poll digital `01 42` do PADMAN
(`ds2u_d`), ainda sem transporte serial validado. MCSERV RPC passou no teste
sintético, mas o jogo ainda não chegou à ativação desse módulo.
Em 09/11/2026, o mantenedor aprovou completar o PADMAN RPC no próprio SDK,
reaproveitando seu HLE libpad, adaptado à entrada real e ao SIF da sessão única.
PADMAN passou nos testes sintéticos de RPC/ABI antigo e novo, entrada real,
modos, pressão, desconexão e saída de atuadores; isso não certifica controle físico.
No GOW, a execução alcançou o streamer original e exigiu SifSetDma/SifDmaStat:
o SDK agora usa o SIF0 físico, com fila limitada, conclusão pelo DMA e payload
opaco, em vez de copiar diretamente para o EE. O reconhecimento da conclusão
continua progredindo durante RPC nativo bloqueante. A regressão transferiu 4 KiB
e outro pedido enfileirado; o diagnóstico comercial avançou ao IRX `ck01`,
preparado offline, e parou em CACHE 0x10 no EE (leitura de tag D-cache).
Em 09/11/2026, o mantenedor aprovou ativar na sessão HLE genérica o modelo
funcional de D-cache existente, mantendo memória, AOT e DMA compartilhados.
A ativação preserva Config convidado, tags desconhecidas e recusas existentes;
não inventa conteúdo de cache nem torna o DMA coerente por cópia adicional.
Passaram a cobertura funcional existente de cache e o teste HLE de DXLTG,
visibilidade de linha suja e writeback via FlushCache do SDK. No teste comercial,
o primeiro bloqueio mudou para DHWBIN no alias uncached 0x20327AC0, antes da
etapa anteriormente alcançada. Em 09/11/2026, o mantenedor aprovou usar no teste
o modo diagnóstico existente de procurar a linha pelo endereço físico. A opção
explícita `--diagnostic-cache-uncached-hits` no runner e na descoberta AOT seleciona
essa hipótese e entra na identidade da descoberta; o padrão mantém a recusa.
Essa hipótese não tem comprovação de hardware.
A sessão HLE fria inicializa tags inválidas por DXSTG no cache compartilhado,
como estado de software do kernel, preservando os dados e bits reservados
desconhecidos. Reset físico mantém PFNs indefinidos; cache pré-configurado não
é reinicializado, preservando linhas sujas existentes.
Com a tradução física diagnóstica e essa inicialização, GOW executou
19.912.349 instruções EE AOT e 377.906 IOP nativas, zero interpretadas, e chegou
à escrita SPU2 0x7CA=8 pelo driver original. Seus efeitos permanecem desconhecidos;
em 09/11/2026 o mantenedor aprovou usar o modo diagnóstico existente de retenção
por escrita de 16 bits, sem afirmar efeitos de áudio desconhecidos. A opção
`--assume-spu2-7ca-latch` do runner e da descoberta AOT seleciona essa hipótese;
leituras, larguras inválidas e o modo padrão continuam recusados. A seleção
é registrada na identidade e no recibo da descoberta. A regressão SPDIF passou
em execução exclusivamente AOT, incluindo reset, leituras e larguras inválidas;
o corpus sintético foi completado e o teste recusa tradução nativa ausente.
No teste com essa opção, o driver passou por 0x7CA e avançou de 10.820.420
para 10.828.264 ciclos IOP (385.750 instruções nativas), parando ao habilitar
o SPU2 sem estado inicial de vozes/entradas estabelecido. A hipótese existente
de reset silencioso foi aprovada pelo mantenedor em 09/11/2026 para o próximo
diagnóstico. A opção explícita `--assume-spu2-quiescent-reset` ativa o estado
existente somente na sessão HLE ainda não executada, antes da configuração de áudio,
e entra na identidade/recibo da descoberta. Não altera transferências, DSP ou
recusas de efeitos não implementados, nem comprova o reset no hardware.
O teste HLE de seleção antes da execução e recusa após configuração passou.
No GOW, o driver avançou até 10.828.503 ciclos IOP (385.980 instruções nativas),
parando no FIFO PIO por ausência de um intervalo explícito por palavra.
Em 09/11/2026, o mantenedor aprovou usar no diagnóstico comercial 1 ciclo
IOP por palavra PIO de 16 bits, o mesmo parâmetro dos testes existentes.
A opção `--assume-spu2-pio-word-cycles=1` seleciona a transferência FIFO/RAM
existente e entra na identidade/recibo da descoberta; não é medição de hardware.
Passaram a regressão FIFO→RAM em um ciclo, a recusa de seleção tardia e os
controles de intervalos inválidos. No GOW, PIO avançou até o contrato síncrono
do RPC 104 do streamer: 19.916.845 instruções EE AOT, 2.317.600 IOP nativas,
zero interpretadas. A medição temporária contou 1.953.465 instruções do worker
em 2.000.056 totais; as demais threads não explicam a maior parte do limite.
A tabela consultada tinha 234 entradas legíveis. A instrumentação foi removida
após preservar a medição compacta. A proposta de continuação RPC no próprio
escalonador SDK, com resposta SIF apenas na conclusão, foi aprovada em 09/11/2026.
Em 09/11/2026, o mantenedor aprovou expor no runner HLE e na preparação
o diagnóstico SPU2 existente de latches não atribuídos para investigar Super
Bust-A-Move. A seleção é explícita, entra no recibo e não valida áudio;
leituras e acessos inválidos continuam recusados. O ensaio chegou à leitura EEA
em 0x1F90033C. O mantenedor aprovou testar o diagnóstico inicial existente
com EEA 0xE/0xF; a opção explícita usa decimais 14:15 e integra o recibo.
Esses valores são hipótese de inicialização, não medição de hardware. O ensaio
chegou a 138.361.795 instruções EE AOT e 253.053 IOP nativas, zero
interpretadas; parou ao habilitar efeitos sem ESA inicial conhecido. Somente
a limpeza da VRAM foi observada, sem menu, gameplay ou FPS medido.
A continuação mantém o callback na thread original, preserva o quadro RpcLoop
e usa as mesmas fatias/relógio; não aumenta o antigo limite de chamadas síncronas.
Cada chamada pendente conserva seu pacote na RAM IOP canônica; filas RPC
distintas progridem no escalonador existente sem reusar esse pacote. A mesma
fila recusa uma segunda chamada inacabada. Transferências SIF0 submetidas
pelo callback precedem sua resposta, preservando a ocupação real do transporte. A sessão e a espera limitada do escalonador EE continuam supervisionadas. O modelo numérico existente de vozes
não dispensa validação desse estado nem implementa automaticamente todo o DSP.
Em 09/11/2026, o mantenedor aprovou unificar as reservas de imagens, pilhas,
metadados e sysmem no alocador existente do SDK, na RAM IOP única.
A faixa gerenciada passa a 0x10000–0x1F0000; buffers baixos do kernel e pilhas
altas de chamadas permanecem reservados fora dela. Imagens relocáveis exigem
nova preparação AOT. O limite anterior de 832 KiB recusava o pedido real de
0x11ADF8 bytes do streamer; o ponteiro zero precedia a corrupção do receptor SIF.
A regressão HLE passou com imagem reservada, alocação grande sem sobreposição,
liberação de falha de carga e proteção das reservas baixas. Onze regiões IOP
foram preparadas novamente, mantendo ABI/cache EE. No teste comercial limitado,
o pool recebeu 0xD5200 e o RPC concluiu; o receptor SIF permaneceu em 0x3277C0.
O jogo passou de 49.111.082 para 108.694.210 instruções EE AOT, com 7.245.364
IOP nativas e zero interpretadas. O novo bloqueio em 0x283ED4 consome incerteza
originada em MUL.S 0x1187F4 (1.0 × 0x39C90FD8); o diagnóstico escalar existente
foi aprovado pelo mantenedor em 09/11/2026 para o próximo teste. A opção explícita
`--assume-ee-early-digit-carry` reutiliza o modelo escalar existente, entra na
identidade/recibo da descoberta e permanece hipótese de referência externa,
sem medição no console. Os demais produtos incertos continuam recusados.
A regressão FPU e quatro controles negativos dos CLIs passaram. O teste
comercial passou do bloqueio escalar para 113.419.490 instruções EE AOT e
7.247.722 IOP nativas, zero interpretadas. O bloqueio seguinte é cdvdman:28
(sceCdStatus): o driver original entrega o byte de status 0x0A com bits 6–7
MMIO desconhecidos; SLTIU em 0x82954 exige o valor inteiro. A seleção proposta
do serviço HLE existente do SDK com estado real do drive foi aprovada em
09/11/2026. Apenas cdvdman:28 usa essa fronteira: consulta o estado canônico
do drive, sem retornar pausa constante nem definir bits MMIO desconhecidos.
As demais exportações seguem o provedor original AOT, com DMA/IRQ e erros
na sessão única; ausência de mídia e IOP parado continuam recusados.
A regressão HLE passou com exportação original sentinela, busca→pausa e IRQ,
sem relaxar o MMIO. No GOW, cdvdman:28 avançou para 118.145.244 instruções EE
AOT e 7.250.244 IOP nativas, zero interpretadas, ainda no logo. A nova fronteira
é a incerteza de MUL.S no índice 2099 da tabela inicial. Comparação isolada dos
4096 produtos com o oráculo inteiro PS2Float de parallel-ps2 deixou cinco
incertos no diagnóstico atual, zero divergências entre os 4091 aceitos. Os
cinco resultados do oráculo coincidiram com a multiplicação normal do SDK;
nenhum vetor físico consultado cobriu esses casos incertos. A proposta de um
diagnóstico separado, com escolha SDK limitada ao intervalo certificado,
aguarda validação. O oráculo não foi incorporado ao runtime.
O framebuffer permanece no mesmo logo,
SHA-256 c6d81d717994f47e6a2ff12c7b4b55e9d05685cb2094269c5ae6cecccd235fc9.
A imagem permaneceu no logo (671.760 pixels escritos); não há áudio/gameplay
comprovado.
Os demais IRX continuam pelo loader/kernel do SDK em AOT. Metadados persistentes
e formatação do cartão ainda param explicitamente; não retornam sucesso fictício.
Não há menu/gameplay comprovado.
O mantenedor autorizou em 08/11/2026 usar diretamente o loader e o kernel IOP
do PS2Recomp com módulos IRX preparados offline em AOT, adaptando as interfaces
à memória e ao relógio únicos, sem outro kernel local ou fallback interpretado.
Isso não certifica apresentação, áudio, menu ou gameplay.
Arquivos/RPC, callbacks específicos de vídeo,
cobertura integral de dispositivos e inicialização completa de jogos/Browser
continuam pendentes. Um
serviço desconhecido ou ausência de thread executável produz recusa explícita.
O formato v1 de checkpoints recusa sessões HLE, inclusive exportação de hash
de estado completo, até incluir os objetos do kernel. Desligar HLE não torna
esse estado serializável: é necessário um novo reset/preparo. Saves antigos não mudam.

Em 08/11/2026, o mantenedor autorizou inicializar a TLB do kernel de 32 MiB
na sessão HLE, mantendo a mesma memória, ASID, permissões, cache e recusas
de regiões não mapeadas. A RAM e o scratchpad HLE passam pela TLB existente;
alterações convidadas invalidam também os guards de código nativo. O reset
do Browser original continua separado e não herda essas entradas.

Com essa inicialização, Super Bust-A-Move (USA) retirou 4.484.175 instruções
AOT e parou em `SifSetDChain` (`0x78`), ainda sem implementação HLE. Shadow
of the Colossus (USA) retirou 1.397.118 e God of War (USA), 1.578.074,
antes de recusar leitura em `0x00000004` após a busca de handler na RAM.
O espelho da tabela de syscalls continua uma lacuna. Todos mantiveram
interpretação em zero e não escreveram no GS; não demonstram gameplay ou
boot original. Em 08/11/2026, o mantenedor validou a tabela de syscalls na
RAM canônica e serviços SIF ligados aos dispositivos EE/IOP existentes,
com layout verificado e recusas estritas de serviços/execução AOT ausentes.
A alternativa de inicializar kernel/IOP pelo firmware AOT não foi escolhida
para este incremento; memória, dispositivos e relógios continuam únicos.
O mantenedor também validou descoberta AOT limitada em Preparar: execução
nativa para no código ausente, captura/verifica a região, compila/cacheia
offline e reinicia dentro de limites explícitos. Jogar apenas carrega esses
overlays quando os bytes correspondem à RAM; não compila nem interpreta.
O incremento cobre regiões EE com escrita convidada observada, até oito
regiões de no máximo uma página de 4 KiB, sem promover padding não escrito
a código. Cada início tem orçamento de 50 milhões de instruções; a descoberta
verifica o limite de 240 segundos entre etapas/fatias de execução, e cada
compilação de região possui limite próprio de 180 segundos.
ELF físico e alias KSEG permanecem distintos; conteúdo, ABI e alias identificam
o módulo. A ativação confere a região inteira pela visão de fetch antes do
primeiro bloco; os guards existentes recusam alterações posteriores.
Em 08/11/2026, o mantenedor validou serviços de sistema IOP HLE com relógio,
RAM e dispositivos canônicos: bootstrap real de buffers/handlers, SIF CMD/RPC
e arquivos/CDVD. Código convidado de módulos originais continua exigindo AOT,
com recusa de serviços/traduções ausentes. A inicialização integral do kernel
IOP pelo firmware AOT não foi escolhida para este incremento. Essa autorização
não certifica a cobertura desses serviços nem o boot de jogos/Browser.
O primeiro incremento inicializa buffers/registradores na RAM IOP e o DMA
SIF1 canônico, despacha CMD de endereço/inicialização/registradores e devolve
RPCINIT por SIF0 real. O relógio avança sem contabilizar instruções IOP
inexistentes; reset original e carga bare-metal removem esse modo. Arquivos,
servidores RPC restantes e execução de módulos ainda são lacunas explícitas. Os callbacks
EE INTC/DMAC compartilham preservação de contexto e executam código AOT.
As regressões sintéticas de HLE, posse SDK e sessão passaram; isso não
estabelece execução de jogos nem boot original.
O mantenedor reafirmou reutilização máxima do PS2Recomp, incluindo serviços,
escalonadores e ferramentas, com adaptação às fronteiras já aprovadas.
O carregador ELF/IRX e as rotinas de relocação de `ps2xIOP` são compilados
diretamente do SDK fixado: o patch 0006 troca somente sua interface de memória
por um adaptador que referencia a RAM IOP canônica. Parser de caminhos também
vem do SDK. Regressões cobrem carga, recusa de ELF inválido, início de IRX e
threads pelo kernel original, prioridade dos exports e RPC sobre RAM IOP única,
sem intérprete. `prepare-native` prepara também os intervalos IRX ausentes e
o recibo carrega suas DLLs com verificação de conteúdo/ABI e vida útil registrada.
Na espera EE por SIF, a adaptação de `EeScheduler::waitForEvent` avança somente
o relógio compartilhado até IRQ real, limitada a 65.536 ciclos IOP por espera;
sem evento ou thread executável, a recusa continua explícita.
Kernel IOP e CDVD também são compilados do `ps2xIOP`, com adaptador para a
imagem montada e RAM existentes. O servidor `0x80000592` faz bind e inicializa
CDVD pela implementação upstream; resultado e recibo retornam pelo SIF0 real.
O heap RPC usa o alocador upstream sobre a mesma RAM; reset HLE valida o IOPRP
solicitado antes de reinicializar os serviços, preservando estado EE e relógio.
Respostas de versão usam ROMDIR/EXTINFO do IOPRP ativo ou da BIOS validada,
compartilhada por referência em Preparar/Jogar. O hash dessa dependência invalida a descoberta,
sem recompilar código de jogo apenas por mudar a BIOS. As regressões cobrem
resposta de 4/16 bytes e recusa de metadados ausentes, sem certificar gameplay.
O Super Bust ainda para no bind CDVD `0x80000596`, após corrigir a validação
comum de descritores de semáforo; não há imagem ou gameplay comprovados.

| Componente | Base existente e fronteira restante |
| --- | --- |
| Launcher | Qt/QML em `launcher/`: catálogo, configuração e início; não substitui o Browser. O worker mantém a adaptação Qt e os comandos de pausa/parada. |
| Conteúdo/catálogo | `frontend/content` e `library`: identificação, caminhos, perfis e persistência sem copiar originais. A seleção de todas as dependências AOT antes de Play ainda não é automática. |
| Preparação/AOT | `ps2n-dev`, `ps2n-aot`, análise e partições CMake: traduções EE/IOP/VU. O launcher prepara/cacheia módulos carregáveis por hash e ABI; módulo existente não prova cobertura do conteúdo. |
| Runtime + HLE | `boot`, `Memory`, EE/IOP e dispositivos conservam estado e semântica compartilhados. O kernel HLE inicial está conectado às syscalls; cobertura de sistema/IOP e equivalência comercial ainda são parciais. |
| GPU Original/Native | `gs_*`, shaders e backends software/Vulkan/DirectX. API gráfica de host não equivale ao modo Native aprimorado, ainda indisponível. |
| Sistema e jogos | ROM/NVM, disco, reset, ELF diagnóstico e checkpoints têm identidades distintas. Browser completo e gameplay não são estabelecidos por builds ou fixtures. |
| Supervisor/adaptadores | `frontend::SessionSupervisor` possui EE/memória/NVM e prepara/executa a mesma sessão para boot e restauração. `ExperimentalSession` adapta esse núcleo a Qt, entrada, áudio e apresentação. Retorno autêntico sistema↔jogo e contratos completos de serviços/adaptadores continuam pendentes. |

Primeira migração: retirar do worker Qt a preparação do boot original e a posse do estado do console, preservando validações de revisão, módulos, checkpoints e recusas. Não se cria outro runtime nem outro estado para GPU/HLE. A restauração experimental usa a mesma instância; sua leitura de manifesto e a seleção de módulos ainda estão no adaptador Qt.

## Contratos registrados nos marcos anteriores

As tabelas e seções históricas abaixo descrevem implementações e evidências de cada marco. Não impõem boot integral, ausência de HLE ou política permanente de fallback; prevalece a diretriz validada acima.

| Componente | Entrada | Saída | Garantias / falhas |
|---|---|---|---|
| `read_file(path)` / `write_text_if_changed(path, text)` | caminho nativo Unicode do host | leitura binária / escrita idempotente | I/O centralizado, 128 MiB de limite de entrada; no Windows CLI `wmain` para paths UTF-16 e prefixo Win32 estendido para long paths, sem editar Registro |
| `parse_ee_elf(span<uint8_t>)` | bytes não confiáveis | `ElfImage` com `PT_LOAD`, entrada, símbolos ELF `STT_FUNC` verificados, evidências de relocation (`R_MIPS_32`, `R_MIPS_26`, pares `HI16/LO16`), contagem de tipos não usados, bytes próprios | valida ELF32 LE/MIPS/ET_EXEC, tabelas de símbolos, limites, alinhamento, sobreposições, faixa EE física e `e_entry`; relocations são lidas como evidência e **nunca aplicadas**; pareamento `HI16/LO16` do ABI; erros explícitos para metadados inconsistentes |
| `Memory::load(ElfImage)` | segmentos validados | 32 MiB RAM carregados, zero BSS; acessos de 8/16/32/64 bits | modo `ElfProgram`: sem alterações ao ELF de entrada; só RAM física e seus espelhos KSEG0/1; desalinhamento e MMIO falham explicitamente |
| `Memory::reset_for_boot(rom0)` | ROM0 validada | modo `HardwareReset`: RAM, ROM0 em `0x1FC00000`, scratchpad, TLB de 48 entradas, registradores do EE | KSEG0/1 pelo barramento físico; kuseg/KSEG2/3 só pela TLB escrita pelo convidado (V/D/G/ASID; entrada S cobre os 16 KiB do scratchpad; entradas nunca escritas não correspondem); regiões de dispositivo nomeadas e `BusError` tipado para toda recusa; observador de acessos para o trace |
| `EeRegisters` (`ee_registers.hpp`) | endereço físico `0x10000000..0x1000FFFF`, GS `0x12000000..0x12001FFF` ou janela do IOP `0x1F800000..0x1F9FFFFF`, tamanho, relógio do EE | timers T0–T3 (`COUNT/MODE/COMP`), latch `0x1000F500`, EE SIO (TX, `SIO_ISR`, configuração), latches DEV9 `0x1F801470/2`, *tool board id* `0x1F803204` (byte `0xFF`, hipótese de varejo), delegação ao `GsRegisters` e ao `MchRegisters` | relógio de 1 ciclo por instrução retirada (hipótese), mais stalls modelados de Q, compartilhado com `COP0 Count`, o GS e o MCH; HBLANK vem do relógio de linha do GS; tudo que não é modelado é recusado com motivo (`DeviceRefusal` → `BusError`) |
| `GsRegisters` (`gs_registers.hpp`) | endereço físico do GS, tamanho, valor, ciclo do EE, guarda de retemporização | `SMODE1/SMODE2/SRFSH/SYNCH1/SYNCH2/SYNCV` retidos (64 bits), escritas de `CSR` (`RESET`, reconhecimento), relógio de linha (NTSC/PAL, `SINT` suspende) | independente de backend, nada é desenhado; bits reservados, outras larguras, leituras e retemporização com timer em HBLANK recusados; recusa não altera o estado |
| `MchRegisters` (`mch.hpp`) | endereço físico `0x1000F400..0x1000F4FF`, tamanho, valor, ciclo do EE | `MCH_RICM` (`0x1000F430`): valida e inicia uma transação serial (layout dos auxiliares da BIOS), cujo efeito na RDRAM só vale na conclusão; bit 31 ocupado por comprimento em SCK × 1000 ns (hipótese); `MCH_DRD` (`0x1000F440`): `SD` de escrita e do último `SRD` | `F400`, `F410`, `F420`, `F450–F4C0` recusados com o registrador nomeado; escrita durante a transação, `CLRR` antes de 16 SCK após `SETR` e outras larguras recusadas; recusa não altera o estado |
| `RdramChain` (`rdram.hpp`) | requisição serial (`SOP`, `SBC`, `SDEV`, `SA`, `SD`) | cadeia Direct RDRAM do datasheet de 64/72 Mbit: `SETR`, `CLRR`, `SETF`, `SWR`/`SRD` de `INIT`, `TFRM`, `TRDLY`, `TCYCLE` e `TEST77`, repetidor SIO (`SRP`) e seleção por `SDEVID` | `SOP` reservados (`0xB`/`0xE` da BIOS), `TCEN`/`TCAL`, outros registradores, acesso antes do `SETR` e `SRD` sem resposta ou com várias recusados sem alterar estado |
| `EEState` | estado por execução | 32×`Register128`, LO/HI (pipeline 0 e 1), 32 FPRs crus, PC, pendência de branch e de transferência indireta, COP0, PC da instrução em curso | `ee_reset_state()` dá o estado de reset do EE; `$zero` imutável; operações de 64 bits preservam a metade alta, `LQ/SQ` movem 128 bits; sem global; sem alegar cobertura total R5900 |
| `analyze_control_flow(ElfImage, entry_roots, tables)` | entrada ELF, funções simbólicas, evidências de relocation, raízes e tabelas opcionais | mapa de instruções, blocos, funções, entradas indiretas verificadas, jump tables provadas e `JR` não resolvidos com motivo | fluxo direto, alvos `JAL` como funções, tabelas provadas por `SLTIU` + `BEQ $zero` e `JR` constantes provados por `LUI` + `ORI`/`ADDIU`, ambos em janela linear sem entradas externas; ponto fixo e reverificação final; nada é aceito por semelhança |
| `generate_aot_cpp(ElfImage, AotOptions)` | CFG e raízes verificadas | TU C++20 com funções por bloco, tabela de despacho e tabela de entradas indiretas; cabeçalho com proveniência | rejeita opcode/delay slot não suportado; **sem** JIT/interpretador implícito; com `interpreter_boundaries` (só `--bios`) lista as fronteiras para o interpretador em vez de falhar; módulo exporta tipo e SHA-256 da entrada |
| `load_bios_rom0(bytes, expected_sha256)` | dump de ROM0 do usuário | `BiosImage`: SHA-256, ROMDIR, EXTINFO, ROMVER (versão, região, tipo, data) | exatamente 4 MiB; ROMDIR/EXTINFO autoconsistentes; recusa qualquer inconsistência; nunca embute firmware |
| `ee::exec<Op>` (`ee_semantics.hpp`) | estado, memória, pc e palavra | efeito R5900 de uma instrução inteira, incluindo MULT/DIV do pipeline 1 (LO1/HI1) e `PADDUW` | fonte única para AOT e interpretador |
| `interpret_instruction(ctx)` | estado no PC atual | uma instrução, inclusive COP0/TLB/ERET/EI/DI/CACHE | para com `GuestStop`, `BusError` ou instrução não implementada; nada é ignorado |
| `prepare_ee_boot` / `run_ee_boot` | `BiosImage`, módulo AOT opcional | `BootReport` (trace, cauda de instruções, ponto de bloqueio) | estado de reset do EE; bloco AOT só no PC exato, senão interpretador registrado; recusa módulo de outra ROM0 |
| `run_recompiled(EEState&, Memory&, stop, budget)` | TU C++ já compilada e estado | número de instruções executadas | delay slots (incluindo anulação de branch-likely), `JR/JALR` só para entradas verificadas, valida instrução não modificada em RAM; rejeita PC dinâmico não coberto, limite esgotado e memória inválida |
| `ps2n-aot` | ELF (ou ROM0 com `--bios`) e destino do `.cpp`, `--entry`/`--table`/`--expect-sha256` opcionais | código traduzido e resumo de evidências | reusa `.cpp` idêntico; nunca copia o ELF/jogo/firmware inteiro |
| `ps2n-boot` | ROM0 do usuário, orçamento, nível de trace | identidade da BIOS, ROMDIR, trace, cauda de instruções, ponto de bloqueio | interpretador puro, ou híbrido quando compilado com a tradução da mesma ROM0 (`PS2N_BIOS_AOT_SOURCE`) |

## Direct ELF e regiões dinâmicas verificadas

`prepare_direct_elf` é um ambiente de desenvolvimento bare-metal explícito, separado de `prepare_ee_boot`.
Carrega `PT_LOAD`/BSS pelo loader comum, inicia kernel mode sem interrupções, SP alinhado e GP explícito;
não instala kernel Sony, serviços HLE ou respostas de syscall. `Memory::DirectElf` mapeia RAM baixa e
scratchpad, enquanto KSEG0/1 usam os mesmos dispositivos do boot ROM0. O IOP fica parado até um payload
R3000A explícito, carregado por `load_iop_program`; isso não é um loader/linker IRX.

Ambos usam `run_ee_boot`, semântica R5900, clocks, IOP, GIF, GS e framebuffer comuns. Count/Compare
sinaliza IP7 e entrega a exceção nos dois motores, com EXL/EPC/BD/BEV e ERET; mantém a hipótese de
um ciclo por instrução, acrescido dos stalls modelados. INTC do EE e timing superscalar continuam incompletos.

`snapshot_ee_code` exporta uma região explícita de RAM Direct ELF somente após conferir um SHA-256
independentemente conhecido; produz ELF determinístico para regeneração AOT offline. `VerifiedAotOverlay`
confere ELF, módulo compilado e bytes já carregados, vincula a prova à instância de memória e permite
retomar o dispatcher comum. Cada instrução AOT continua conferindo seus bytes; modificação posterior
falha explicitamente. Não há JIT, execução de compilador em runtime ou cache de firmware compartilhado.

SIF1 implementa o subconjunto EE canal 6 normal → FIFO limitada → IOP canal 10 destination chain,
com transferência real e backpressure. VIF1 implementa NOP/DIRECT → GIF PATH2; outros comandos e
arbitragem concorrente falham. Contratos, métricas, instruções e limites em [M3.0](M3.0-STATUS.md).

## Organização futura (interfaces propostas, NÃO implementadas)

- **disc/importer:** detectar disco, serial, região, hash e preservar caminho original; biblioteca indexada sem copiar ISOs.
- **EE ISA/dispatch:** cobertura R5900/MMI/FPU/COP0, descoberta de funções, ELF relocável, overlays, saltos indiretos, syscalls e cache de tradução. Preservar os alvos AOT e de referência existentes durante a migração; mudanças da política de fallback/JIT exigem validação.
- **EE memory/bus:** tradução de endereços, scratchpad, DMA, dispositivos, interrupções, atomicidade, proteção e invalidação de código modificado.
- **IOP:** R3000A, IRX, SIF/RPC, CDVD e sincronização.
- **VU0/VU1 + VIF/GIF/DMA:** macro/micro, tempos e semântica vetorial reais.
- **GS (fiel):** interfaces de comandos VRAM/texturas, provas de imagem e backends modernos; **Native** renderizará através de contratos compartilhados, nunca alterando física/temporização.
- **SPU2, controles e memory cards:** I/O persistente e seguro, áudio e sincronização.
- **BIOS e HLE:** executar a interface original traduzida AOT com recursos do usuário e serviços HLE nativos quando necessários; preservar revisões/regionais e não distribuir firmware. (M2.0 já valida a ROM0 e inicia o EE; a M2.6 carrega a NVM do MECHACON do dump do usuário, validada contra o perfil; ROM1/ROM2/EROM e a maior parte dos dispositivos seguem pendentes.)
- **launcher:** gerenciador gráfico, importação sem duplicar, AOT automático, diagnóstico, salvamento e execução nativa da BIOS original e dos jogos, com serviços HLE quando necessários.
- **platform:** filesystem Unicode, paths longos, SIMD, memória executável, GPU, áudio e input isolados por backend; API multiplataforma única.

## Posição sobre referências

- **PS2Recomp**: kernel HLE incorporado por adaptação da revisão `e5636981…`, conforme validação acima. GPL-3.0 e proveniência preservadas; limites e stubs do upstream não são prova de compatibilidade. O restante permanece disponível para integrações revisadas, sem substituir silenciosamente o runtime compartilhado.
- **PCSX2**: `pcsx2/Interpreter.cpp`, `pcsx2/Memory.cpp`, diretórios R5900, GS, SPU2, IOP: referência principal para especificação observável e testes futuros; não reaproveitar código GPL-3.0+.
- **Play!**: HLE do sistema é candidato aos serviços nativos autorizados; executar a interface original ainda exige seus próprios artefatos AOT e recursos. Licença tipo BSD 2 cláusulas, mas conteúdo deve ser revisado caso a caso antes de integrar.
- **N64Recomp**: modelo útil de separação compilador/runtime (licença MIT); arquitetura de N64 não é compatível com o PS2 sem projeto específico de hardware.

Ver `LICENSE-DECISION.md` para a decisão completa.

## M1.1 — Critérios verificados

Consultar [M1.1-STATUS.md](M1.1-STATUS.md) para casos de teste, limitações e contrato de despacho. O modo GS/Native e o sistema original do PS2 continuam **não implementados**.

## M1.3 — Evidências, provas e entradas indiretas

Fluxo de evidência, do mais forte ao mais fraco, sem heurística de semelhança:

1. **Metadados ELF verificados:** `e_entry`, `STT_FUNC`, relocations `R_MIPS_32`/`R_MIPS_26`/`HI16+LO16` conferidas contra os bytes vinculados (`src/relocations.cpp`).
2. **Fluxo direto:** alvos de desvios, `J`, `JAL` (raiz de função) e continuações de chamada.
3. **Provas no código:** jump tables com limite `SLTIU` + guarda `BEQ $zero` em janela linear sem entradas externas, iteradas até ponto fixo e reverificadas ao final (`src/control_flow.cpp`).
4. **Indicações explícitas do desenvolvedor:** `--entry`, `--table` (validadas, nunca embutidas por jogo).

Em runtime, `JR/JALR` só alcançam `indirect_entries` (raízes, continuações, alvos de tabelas provadas); o resto falha fechado. Detalhes, testes e limitações: [M1.3-STATUS.md](M1.3-STATUS.md).

## M2.0 — Boot do EE a partir do vetor de reset

```
ROM0 do usuário ──load_bios_rom0──► BiosImage (SHA-256, ROMDIR, EXTINFO, ROMVER)
        │                                   │
        │ ps2n-aot --bios                   │ prepare_ee_boot (recusa módulo de outra ROM0)
        ▼                                   ▼
AotModule (blocos + SHA-256) ──► run_ee_boot ──► bloco AOT no PC exato ──┐
                                      │                                  ├─► ee::exec<Op> (semântica única)
                                      └──► interpret_instruction ────────┘     + COP0/TLB/ERET/CACHE no interpretador
                                                   │
                       Memory (HardwareReset: RAM, ROM0, scratchpad, TLB, dispositivos nomeados)
                                                   │
                         BootReport: trace reproduzível, cauda, ponto de bloqueio explícito
```

No marco M0/M2.0 histórico, o interpretador era o fallback **explícito**: cada troca de motor aparece no trace e nada que não seja modelado é ignorado. Detalhes, testes e limitações: [M2.0-STATUS.md](M2.0-STATUS.md).

## M2.1 — Guiado pela BIOS real

Cada bloqueio da ROM0 do usuário vira o menor modelo sustentado por evidência (`EeRegisters`, MMI, `Count`, correções da TLB), com teste sintético próprio; o firmware e seus traces ficam fora do repositório. Estado, ponto de bloqueio atual e hipóteses: [M2.1-STATUS.md](M2.1-STATUS.md).

## M2.2 — GS privilegiado e relógio de linha

`GsRegisters` guarda só o estado de controle do CRTC (nenhum backend gráfico). `SMODE1` define o relógio de linha que gera o HBLANK dos timers do EE, a partir do mesmo relógio do EE usado por `COP0 Count`. A análise de fluxo prova `JR` com destino constante (`LUI`/`ORI`), o que leva a tradução AOT da BIOS real além do vetor de reset. Estado, ponto de bloqueio (MCH) e hipóteses: [M2.2-STATUS.md](M2.2-STATUS.md).

## M2.3 — MCH e cadeia Direct RDRAM

`MchRegisters` modela só a interface serial do controlador de memória (`MCH_RICM`/`MCH_DRD`). Por trás dela, `RdramChain` executa as transações de controle da RDRAM como o datasheet da Rambus as define. O tempo ocupado deriva do mesmo relógio do EE. Os registradores de comando do MCH sem documentação (`F410` e vizinhos) continuam recusados, por isso a BIOS real ainda para no mesmo ponto. Evidência, ordem dos acessos da BIOS e decisão pendente: [M2.3-STATUS.md](M2.3-STATUS.md).

## M2.4 — Conclusão das transações e registradores de temporização

`MchRegisters` guarda o estado da cadeia antes e depois da transação em andamento. A cadeia (`chain(now)`) e o dado do `SRD` só mudam quando o bit 31 zera, mas a validação acontece no `SW` que inicia a transação. `RdramChain` modela os registradores de temporização que a BIOS escreve antes da enumeração. Evidência sobre `F520`/`F410` e insumos pendentes: [M2.4-STATUS.md](M2.4-STATUS.md).

## M2.5 — Perfis de hardware e controle do MCH

`ConsoleHardware` (`console.hpp`) guarda o que a BIOS lê do próprio hardware e nenhum ROM0 contém, por modelo, placa e ROMVER: hoje `D_ENABLER`, com a evidência de cada valor. `prepare_ee_boot` recusa um perfil de outra revisão de BIOS; `EeRegisters` lê `0x1000F520` do perfil ou recusa com nome. `MchRegisters` acrescenta os latches de controle `F400`–`F4C0` e a operação do `F410`, além da inicialização dos pinos SIO (`SOP 1110`), que chega à `RdramChain` como `sio_pin_initialization()`. Hipóteses e evidência: [M2.5-STATUS.md](M2.5-STATUS.md).

`Iop` (`iop.hpp`) é o R3000A do caminho de boot, dono da própria RAM de 2 MiB, ROM0 e registradores de I/O (INTC, DMA, CDVD/MECHACON). `EeRegisters` o contém e o executa até o tempo do EE (`sync_iop`, razão 8:1) sempre que o EE lê a RAM do IOP em `0x1C000000`; o IOP nunca altera estado do EE, por isso a execução preguiçosa é determinística e igual para interpretador e AOT. Valores desconhecidos são rastreados por registrador e RAM; uma leitura do EE de byte não escrito, ou depois de o IOP parar, é recusada com a razão do IOP.

## M2.6 — NVM do MECHACON e núcleo do IOP

`NvmImage` (`nvm.hpp`) é a NVM do próprio console do usuário: `load_nvm_image` valida tamanho, SHA-256 opcional e a identidade contra `ConsoleHardware::mechacon` (layout, ModelID, ConModelID) e o nome do modelo. Ela chega ao IOP por `prepare_ee_boot` → `Memory::reset_for_boot` → `EeRegisters::reset` → `Iop::reset` (ponteiro não proprietário; sem NVM, as leituras dela param o IOP). `ConsoleHardware::dev9_revision` dá o `DEV9_R_REV` medido.

No `Iop`, um registrador desconhecido carrega a máscara dos bits conhecidos (`ANDI` que só usa bits conhecidos produz valor conhecido); os timers 0–5 avançam por ciclo do IOP e geram `I_STAT`; exceções (`SYSCALL`, `BREAK`, interrupção) seguem o R3000A, e a linha de interrupção que depende de fonte não modelada para o IOP. Tudo continua interno ao IOP, executado de forma preguiçosa até o tempo do EE. Detalhes: [M2.6-STATUS.md](M2.6-STATUS.md).

## M2.7 — VBLANK, ordem EE/IOP e SIF

`GsRegisters::vertical_clock()` deriva o campo do `SYNCV` sobre o relógio de linha, ou diz por que o tempo é desconhecido, e `timing_generation()` muda a cada alteração possível. `Iop::run_until(ciclo, &gs)` levanta `I_STAT` 0/11 nas bordas.

Regra de ordem: o IOP nunca roda à frente do EE, e `EeRegisters` chama `sync_iop()` antes de cada leitura de estado do IOP (RAM, SIF) e de cada escrita que o IOP observa (GS, SIF). Assim, o resultado depende só da sequência de acessos do EE, igual para interpretador e AOT. Um escalonador por eventos com IRQs do IOP para o EE (INTC do EE) fica para quando o firmware precisar deles.

Os registradores do SIF são estado do `Iop`, acessados pelo EE por `ee_sif_read`/`ee_sif_write`. O DMA do SIF ainda não é modelado. Detalhes: [M2.7-STATUS.md](M2.7-STATUS.md).

## Ferramentas de desenvolvimento e observabilidade

`ps2n-dev` orquestra as CLIs existentes em um build CMake exclusivo, sem
copiar conteúdo ou duplicar o runtime. Identidades de fontes/cabeçalhos
participam dos comandos de compilação gerenciados, incluindo Visual Studio;
análise/AOT são reutilizados por conteúdo, opções e identidade das ferramentas.
Perfis de firmware não compartilham seus artefatos originais.

`DiagnosticRecorder` é opcional em `BootOptions`. O `Tracer` comum observa
as mesmas tentativas de instrução/barramento nos dois motores; os históricos
IOP/GIF/vídeo podem ser limitados e observados sem mudar efeitos de hardware.
O anel registra só sua janela; streaming explícito declara truncamento e
o comparador exige sequências completas dentro da cobertura declarada.
Inspeção de estado é passiva e limitada, sem API de restauração. Capturar
RAM e registradores não satisfaz o contrato de checkpoint completo.

`ps2n-analyze` reutiliza `analyze_control_flow`; símbolos e mapas externos
não autorizam patches ou limites inferidos. IRX é identificado separadamente
como metadado IOP, sem decodificação R5900. Contratos e limites em
[DEV-TOOLS](DEV-TOOLS.md).
