# PS2 — validação atual e próximos testes

## Browser da BIOS USA — 19/12/2026

Windows x64 Release, MSVC, paraLLEl-GS Vulkan em Fidelity, RTX 4070. A partir da ROM0 USA 2.00 de 14/06/2004 (`6d23d001daf2…`), em árvore de preparação separada, sem disco e sem arquivos de sessão, execute:

```text
ps2n prepare-bios <ROM0> SCPH-70012:GH-032-22 --virtual-nvm
```

O descompactador gera a imagem EE do OSDSYS (`ea33e53c55aa…`, 823.156 bytes, entrada `0x200000`) e o recibo antes do primeiro boot. Em `7abbad7`, uma saída com código zero ocultou um destino de JR ausente antes do menu. O patch 0267 reconhece tabelas com salvamentos de pilha intercalados e permitiu chegar à escolha de idioma. X revelou um JALR sem tradução. O patch 0268 identifica funções em tabelas de registros referenciadas pelo código alcançável. A análise usa os bytes originais, sem endereços importados de execuções. O código EE foi regenerado em diretórios de conteúdo vazios. As bibliotecas do runtime da compilação nova foram mantidas.

O Ninja agora acompanha a presença de `generated` e `game.txt`. O teste `prepared-content-refresh` intercala a configuração de um módulo EE e a conclusão da preparação, verifica o alvo e exige reuso sem nova configuração.

**Resultado na revisão com 0267 e 0268.** O primeiro boot do executável gerado, com NVM virtual e cartões de teste vazios, passou por idioma e preferências até a tela de conclusão. O menu original abriu o Browser e mostrou o cartão 1. No segundo processo, apenas a EEPROM de teste foi copiada. O controle simulado acionou X, círculo e X. As imagens confirmaram cartão 1, retorno ao menu e reentrada. As duas sessões encerraram pelo comando de parada, sem alvo EE ausente. Repetir o preparo manteve hashes e datas da ROM, do OSDSYS, da imagem descompactada, do recibo, das duas configurações e do executável.

**VU1 no Browser.** O carregador compactado do OSDSYS não expõe os envios [VIF MPG](https://github.com/ps2dev/ps2sdk/blob/master/ee/packet2/include/packet2_vif.h#L145-L157). A preparação agora analisa também a imagem EE extraída da ROM0, separada dos discos, sem usar registros de sessões. Compilou 11 programas, com 151 entradas e 197 blocos. Repetir o preparo preservou hashes e datas do código VU, executável, OSDSYS e recibo.

No teste isolado contra `03a00a0`, as duas versões receberam cópias da mesma EEPROM de teste. X, círculo e X abriram o cartão 1, voltaram ao menu e reabriram o cartão. Ambas confirmaram a parada após 36 capturas em 48,3 s. As animações variaram e a imagem final coincidiu pixel a pixel. A VU1 passou de 9.821.158 pares escalares para 9.843.504 nativos, sem pares escalares ou de fim de fatia. A CPU do processo passou de 38,61 para 35,81 s em um par de sessões, insuficiente para concluir ganho de FPS. No dispositivo simulado, o contador de falta de amostras do SPU2 passou de 148.755 para 150.258.

**Configuração do sistema.** Até `5f2ce4d`, concluir o assistente em NVM nova e selecionar System Configuration com ↓ e X encerrava o executável com código zero, sem confirmação de parada. O supervisor já detectava o alvo JALR ausente. O patch 0269 reconhece em código alcançável o uso de uma tabela pelo descritor, pela multiplicação do índice pelo tamanho do registro ([MULT no R5900](https://github.com/PCSX2/pcsx2/blob/master/pcsx2/R5900OpcodeImpl.cpp#L420-L430)) e pela chamada à coluna de métodos. Exige limites válidos, coluna chamada completa, pelo menos duas colunas completas e entradas de função verificadas.

Com a imagem EE regenerada offline, a BIOS abriu Clock Adjustment e círculo voltou ao menu. A segunda sessão repetiu cartão 1 → menu → cartão 1. Ambas confirmaram a parada sem alvo ausente. A validação cobre navegação com botões simulados, sem editar o relógio. O próximo teste é reproduzir a falha histórica de formatação em cartão descartável. Controle físico, áudio audível, desempenho sustentado e outras BIOS seguem sem validação.

## Atual — preparação integralmente offline nos seis jogos (15/12/2026)

`ps2n prepare` de cada disco sem registros de sessão; sessões de 100 s a frio sem controle (Black também a partir do savestate `m1`), `PS2N_VU1_THREAD=1`, Windows x64, RTX 4070. Parte das sessões dividiu a máquina com builds de outro projeto, então o vblank/s é só indicativo. Nenhuma sessão reportou alvo EE ausente. A descoberta acha também as bibliotecas de rotinas VU guardadas cruas no executável, que o jogo copia para os programas que monta: o Killzone tem 6 imagens dessas, com 124 corpos de rotina.

| Jogo | Preparação | Microcódigo achado | VU compilada / interpretada (pares) | vblank/s | Pico |
|---|---|---|---|---|---|
| Super Bust-A-Move | 8,5 min | 1 imagem | VU sem uso | 59–60 | — |
| God of War | 9,9 min | 7 imagens, 480 entradas | 6,36 G / 48 M (0,75%) | ~60 | 675 MiB |
| Black (m1) | 6,4 min | 29 imagens (3 cruas), 15 corpos, 872 entradas | 7,95 G / 2,05 M (0,026%) | 47–59 | 694 MiB |
| Killzone | 7,1 min | 7 imagens (6 cruas), 124 corpos, 513 entradas | VU1 7,4 M / 0,49 M (6,3%; antes 0 / 6,5 M) | 28–60 | 654 MiB |
| Simpsons Hit & Run | 18,2 min | 2 imagens, 175 entradas | 58 M / 0 | ~40 após carregar | 688 MiB |
| Shadow of the Colossus | 16,9 min | 13 imagens (MANAGER.XFF), 1349 entradas | 4,68 G / 0,26 M | ~3 nos primeiros 40 s, depois 20–46 | 678 MiB |

O resíduo do Black caiu de 11,9 M para 2,05 M pares: num salto por registrador cuja delay slot carrega o registrador lido pelo destino, o núcleo aplica o stall do primeiro par antes da busca (o que `fastStep` faria) e, assim assentado, entra na variante compilada.

Tempo de preparação: a compilação C++ do EE domina a primeira importação. No Killzone são 245 MiB de C++ para um ELF de 4,3 MiB, 165 CPU-min e 9,8 min em 16 threads; a função mais lenta leva 38 s no MSVC `/O2` (55 s com `/O1`). Numa re-preparação, ~5 min eram custo fixo: o disco reextraído e o `game.txt` regravado mudavam os mtimes de entradas do configure, e o ninja regenerava o CMake (88 s de configure e 36 s de geração para os 24 jogos da árvore); depois o `prepare` forçava um segundo configure. Agora a extração só regrava arquivos com bytes diferentes, o `game.txt` fica igual e o configure só roda quando o CMake o pede. A re-preparação do Black caiu de 6,4 min para 41 s.

Pendências, em ordem:
1. Compilador único desde 21/12 (ver [arquitetura](ARCHITECTURE.md)): LLVM 23.1.7 `clang`/`clang++` + `lld` no Windows e Linux, Apple clang no macOS, como no x360-native; MSVC `cl`, clang-cl e GCC removidos. O CI de `02d2de5` passou nos seis alvos. Em 21/12, os seis discos foram preparados a frio em `out/build-llvm`, um por vez, com builds de outro projeto na máquina: Super 2,9 min, GoW 6,1, Black 5,6, Killzone 9,2, Simpsons 6,7 e SotC 5,5. O microcódigo VU achado é idêntico ao da tabela acima, sem pares deixados ao núcleo na preparação. Os tempos da tabela são anteriores à extração incremental, então não isolam o compilador. Faltam o fps em jogo contra os números acima e a instalação limpa do pacote, com o LLVM baixado pelo launcher/ps2n.
2. Killzone: o resíduo VU1 são os stubs de 2–3 pares montados em execução (`IADDIU vi1,vi0,imm; JALR`, fim `NOP[E]`), com imediatos escolhidos pelo EE. Alternativas: (a) entradas com imediato mascarado, que mudam o contrato do registro VU; (b) avaliação estática da rotina EE que monta os programas; (c) manter, pois são poucos pares por chamada e o núcleo é exato.
3. GoW `0x1238` (16 M): rotina curta que retorna por JR nos primeiros pares, onde a equivalência de tempo recusa estados em voo.
4. SotC: a partida lenta era o relógio do EE, não a VU. O kernel HLE não cobrava ciclos, e uma espera de 2 s do jogo trocava de thread cerca de 45.600 vezes por campo, cada uma com uma exceção C++. O patch 0274 cobra o mínimo contado no kernel original (54 instruções por chamada, 244 com contexto, 90 por troca) e tira do caminho quente uma leitura do relógio do host e um mutex por chamada. A espera passou de 3–5 para 41–60 campos/s; na abertura, a partir do mesmo save state e com a máquina carregada, de 17–26 para 24–32 quadros/s. O Black ficou igual. Faltam medir os outros quatro jogos. O unwind de exceções continua sendo o custo de cada troca, e trocar esse mecanismo é decisão de fronteira do runtime HLE. O patch 0275 corta o que o worker VIF1/VU1 gastava fora dos programas: 64 KiB zerados a cada MSCAL, cópia e trava por pacote do XGKICK, o caminho geral do VIF1 para UNPACKs comuns e a nova busca de programas quando o MPG repete o mesmo código. O worker gasta cerca de 5% menos por unidade de tempo de programa VU1 (1,302 contra 1,367, por amostragem). O patch 0276 corrige a causa principal da abertura abaixo da velocidade: ler CHCR apagava STR enquanto o worker VIF1/VU1 ainda executava a transferência, o jogo se dava por pronto e parava em VIF1_STAT com o relógio do EE congelado (55% do tempo da thread do EE). Agora CHCR e VIF1_STAT dizem que o canal está ocupado, sem esperar. A abertura foi de 37–39 para 60 campos/s, com 20 quadros/s: cada lista custa cerca de 18–19 ms de VU1 no console, mais de um campo, e o jogo só envia a próxima no vblank seguinte ao que a vê pronta. O fim do DMA ainda segue o tempo do host, não os ciclos do VU1; um worker que passe de um campo onde o console não passaria custa um vblank ao jogo. O patch 0277 trata listas de desenho com interrupção VIF1 por lote (Simpsons: Hit & Run): o STC do handler rodava VIF1 e VU1 na thread do EE e recopiava o resto da lista a cada parada; agora o worker continua a lista de onde parou. Com os saltos VU1 por tabela guardada em memória também descobertos na preparação, o bairro foi de 5–9 para 60 campos/s, com 26–37 quadros/s. Black e SotC ficaram iguais. O patch 0278 trata do limite seguinte no gameplay do SotC, a thread do EE. O código gerado era grande demais para o cache de instruções (cerca de 150 bytes por instrução do PS2 nos módulos XFF, que não usavam registradores locais), e um salto para outra função no fim de uma chamada desmontava a pilha nativa inteira até o escalonador (55 mil vezes por campo no salão do templo). Agora os módulos usam a mesma forma do programa principal, uma chamada grava só os registradores alterados, acessos fora da RAM e a soma e a multiplicação vetoriais do VU0 ficam fora de linha, e a própria chamada segue os saltos finais da função chamada. O executável do SotC caiu de 113 para 74 MB. No salão, com a máquina livre, foi de 47–50 para 60 campos/s, com 30 imagens/s; no campo aberto, com 12 núcleos ocupados por outros programas, de 35 para 52. O patch 0279 corrige um efeito que a CPU mais rápida expôs: a lista VIF1 termina em tempo do host, e um jogo que espera girando num laço gastava o tempo do campo inteiro em poucos milissegundos, dormia até o vblank e só então via a lista pronta (Simpsons: de 27–30 para 18–22 imagens/s no início do bairro). Agora, enquanto a thread VIF1/VU1 trabalha, o relógio do EE não passa do relógio do host, com 16 conferências por campo; a mesma cena ficou em 60 campos/s com 29–32 imagens/s e menos CPU; andar e dirigir foram medidos depois, também a 60; missões não. O patch 0280 trata do código VU1 do God of War, do Killzone e dos demais: o compilador gerava blocos separados para estados de pipeline que se comportam igual, estourava o limite de 24 por endereço e devolvia o resto ao interpretador, e não ligava as rotinas chamadas por JALR. Agora estados que só diferem em escritas que ninguém lê antes de terminarem dividem o bloco, um programa compilado passa direto para o próximo, e o que já se sabe de cada conjunto de microcódigo é guardado (o Killzone alterna mais de cem). O C++ gerado caiu de 20 a 70% por jogo. No replay de execuções reais do God of War o custo caiu de 44 para 16 ns por par, sem diferença contra o núcleo nem a referência. A descoberta de rotinas soltas passou a aceitar trechos densos sem NOP e rotinas com um JR no meio. O patch 0281 acorda a thread de pacotes do GS por grupos, não a cada pacote pequeno. Com a máquina carregada (7 a 13 núcleos de outros programas), a luta inicial do God of War foi de 14–16 para 25–27 imagens/s, a 60 campos/s, e a primeira missão do Killzone, de 35–56 para 60 campos/s, com 18–29 imagens. Com 12 núcleos ocupados ela ainda cai para perto de 40. O filme de abertura do God of War, decodificado na thread do EE, fica em 32–46 campos/s nessa carga. O save state não guarda o estado das portas do controle no HLE: ao carregar, o Simpsons mostra o controle desconectado. SWAT: Global Strike Team foi o primeiro jogo cujo ELF guarda os nomes das funções e o primeiro que troca de programa (tocador de filmes no disco), e expôs cinco defeitos gerais. O patch 0282 deixa o MADR depois do último dado quando um DMA termina. O patch 0283 permite desligar a troca de rotinas só pelo nome (`symbol_stubs = false`), e a preparação sempre a desliga: vale apenas a identificação por assinatura. Os outros ELFs EE do disco passam a ser preparados com o jogo, e LoadExecPS2 os inicia sem reiniciar o console. O patch 0284 descarta as regiões de código do programa substituído. O patch 0285 tira o limite de 65.536 ciclos por microprograma: o SWAT desenha as três passadas de exposição, 140 páginas cada, numa única execução da VU1, e o corte deixava a cena amarela e verde; só um programa que passe de um segundo de console sem terminar é abandonado, com aviso. O SWAT lê uma amostra da tela (32x32) em todo quadro, e o EE espera o GS terminar tudo o que veio antes. O patch 0288 devolve essa espera ao relógio do console, que ficava parado; o 0287 deixa recuperar até três campos de atraso; o 0289 solta a thread do GS assim que o quadro da janela foi copiado, sem esperar os pixels; o 0290 faz o laço que só consulta um registrador chegar ao próximo evento em menos voltas, menos enquanto uma lista do VIF1 roda na outra thread (ali o passo maior gastava o campo à toa: Simpsons caiu de 25–30 para 7–10 imagens); e o renderer passa a aceitar quatro envios pendentes, em vez de dois. Abertura, filmes, menus e o começo da missão ficam em 60 campos, a missão com 30 imagens; em tiroteio, medido antes do último ajuste, caía para 33–50, com 15–20 imagens. A cobrança fixa do relógio do EE por volta de laço e por chamada terminou no patch 0306. Pontos salvos do SWAT eram recusados porque o jogo guarda dados no `.text`; o limite passou de uma palavra em mil para uma em cinquenta. Ao carregar um deles o jogo pede para reconectar o controle e o Start não volta à partida (perda do controle já conhecida). Rodada de 30/12, com os patches 0302 a 0308, o SPU2 adiantado só quando há amostra e a espera do host corrigida com a janela coberta: os oito jogos preparados, abertos do zero com o controle de teste e a máquina livre, ficaram em 59–60 campos/s em jogo (Black, God Hand, God of War, Killzone, Simpsons a pé, Super Bust-A-Move, o templo do SotC e o começo da missão do SWAT). Restam quedas de poucos segundos na partida (SotC 48–57, GoW 55) e uma no carregamento do bairro (Simpsons 55). O Killzone em combate é limitado pela thread do EE, que caiu de 74–76% para 65–67% de um núcleo (três pares alternados). O tiroteio do SWAT, que caía para 33–50, não foi medido de novo: o roteiro automático não chega aos inimigos.
5. Dependências de sessão (regra offline de 15/12): módulos EE fora de xff2 e SNR2 (overlays, e os `MODULES/*.REL` do Killzone, SNR2 que o preparo não procura porque o ELF do jogo não traz as tabelas do carregador) só entram pelo laço de captura `guest-load` de `ps2n run`; para o Browser, `--prepare-exec` ainda existe como caminho legado quando falta o módulo. O preparo validado acima gera a entrada diretamente da ROM. Não use capturas para completar traduções.
6. Tabelas sem limite provado. Nos artefatos locais anteriores, somando uma promoção por função em `recomp.log`, GoW teve 12.743 entradas, Killzone 5.717, Simpsons 347, Super Bust-A-Move 149 e SotC 134. O log de Black estava vazio. Começar por `sub_002A5B20` de GoW (11.768 casos de retomada em 86.965 linhas). Conferir todos os caminhos até o salto, inclusive reentradas, antes de restringir destinos. Comparar com geração a frio da mesma revisão e ABI, pois os logs antigos misturam builds.
7. Aritmética de console na VU (patches 0271 e 0272, 22/12/2026): o 0272 barateia o caminho compilado sem mudar resultado nem flag. Na missão 1 do Black, pelo savestate m1, três sessões de 38 s deram 22,6, 25,2 e 23,5 fps, intercaladas com o executável de antes da aritmética exata (29,2 a 29,3); com o 0271 sozinho, 14,9 no mesmo dia. AVX2, `-O2`/`-Os` e outros limites de registradores não mudaram o fps. O patch 0273 (24/12) tirou uma espera do fim da cadeia: a apresentação segurava o estado do GS enquanto esperava a GPU e travava a decodificação dos pacotes. Agora ela marca o ponto na fila do GS e libera o estado. Com savestate m1 novo e a máquina mais livre, três pares intercalados de 38 s, na mesma árvore, deram 29,9, 29,6 e 29,4 fps contra 27,8, 28,3 e 22,1 sem o patch. O jogo limita a 30 e o worker segue ocupado ~85% do tempo, então cenas mais pesadas ainda podem cair. As lacunas de medida física estão na [arquitetura](ARCHITECTURE.md), e no teste `transfer` restam os registradores reservados vi19 e vi24.
8. "Formatting failed" e savestates anteriores a 1ff3f2c (recusados: o componente MVU_ saiu com o microVU).

| Componente | Origem na preparação | Dependência de sessão |
|---|---|---|
| EE executável principal | análise estática do ELF | nenhuma |
| Módulos xff2 (SotC) | `link_xff_file` e importações declaradas | nenhuma |
| Módulos SNR2 (God Hand, 81 em `_DATA.AFS`) | `link_snr_module`; as chamadas do ELF a eles são lidas da RAM; o vínculo cai no `FlushCache` quando o código muda | nenhuma |
| Outros módulos/overlays EE | só captura `guest-load` | obrigatória (lacuna 5) |
| BIOS/Browser | imagem EE e entrada do OSDSYS extraídas da ROM | nenhuma para a preparação USA acima. Outras revisões exigem teste próprio |
| IOP | residentes da ROM e substitutos SIF do disco | nenhuma; IRX restantes interpretados com aviso |
| VU0/VU1 | MPG, bibliotecas cruas, corpos de rotina | nenhuma; `PS2N_VU_RECORD=1` só diagnostica |
| Pipelines GS (VkPipelineCache) | — | cache opcional de desempenho |

---

**Histórico por assunto.** As seções abaixo preservam as evidências nas datas indicadas. Para retomar, use primeiro os resultados e as pendências acima.

## Atual — alpha nativa e CI de release em seis plataformas (07/12/2026)

A alpha atual [v0.1.0-alpha.2](https://github.com/fabegalo/ps2-native/releases/tag/v0.1.0-alpha.2), tag de `1c56466`, substituiu a alpha.1 a pedido do mantenedor em 07/12/2026; a Release anterior foi removida. A [execução de lançamento 47947926195](https://github.com/fabegalo/ps2-native/actions/runs/47947926195) passou nos seis hosts nativos: Windows x64/ARM64, Linux x64/ARM64 e macOS Intel/Apple Silicon. Cada pacote passou build Release com paraLLEl-GS, testes de conteúdo/runtime/launcher, verificação de arquivos e arquitetura, compilação/link/execução do probe pelo SDK portátil e automação do launcher com imagem sintética pública. O CI conferiu os seis arquivos e SHA-256 após download e upload ao rascunho antes de publicar; os seis pacotes (~1,76 GB) estão na Release. Os arquivos `.sha256` ficam internos ao CI e não são publicados como downloads. Windows inclui a configuração guiada dos componentes MSVC/Windows SDK pelo launcher. Passaram os testes de contrato de cancelamento/falha/retomada, a detecção da toolchain real e a verificação do bootstrapper Microsoft; a instalação completa em Windows limpo ainda não foi validada. Os artefatos intermediários do Actions têm retenção de sete dias. Os pacotes Windows exigem MSVC mínimo 1952. Dependências, formatos e pré-requisitos estão em [LAUNCHER](LAUNCHER.md). A [candidata de c5bc85c](https://github.com/fabegalo/ps2-native/actions/runs/47943949798) também passou na matriz completa.

O patch SDK 0231 corrigiu a ordem dos operandos de multiplicação VU no GCC x64, preservando o teste de NaN. O patch Granite verificado completa temporização Darwin e cálculos escalares; a exportação do SDK preserva whole archives e frameworks opcionais. A distribuição Windows segue os imports reais, inclusive do Python, preservando CRTs necessários e removendo sua cópia híbrida não utilizada. Os arquivos originais baixados no cache permanecem intactos; as árvores preparadas usam os patches verificados.

Main/PR/manual geram candidatos. Em 07/12/2026, o mantenedor autorizou substituir a primeira alpha pela `v0.1.0-alpha.2`, com o fluxo guiado do Windows. A publicação pela tag exige um commit da main, os seis pacotes e a conferência dos arquivos enviados a um rascunho. O pacote Windows x64 de `6998c53` também foi baixado e verificado localmente; seu launcher passou pelas sete páginas, importou o Super autorizado e persistiu a biblioteca usando D3D11/RTX 4070. A evidência interativa de BIOS/jogos permanece restrita aos testes Windows x64 abaixo; CI offscreen/probe sem conteúdo não certifica gameplay ou GPU nos demais hosts. A validação Windows inicial de `25c4f80` permanece na [execução 47779399475](https://github.com/fabegalo/ps2-native/actions/runs/47779399475).

## Atual — ciclo original pelo supervisor e launcher (07/12/2026)

O comando `ps2n console` e as ações do launcher compartilham um `PS2Runtime`, a mídia CDVD, cartões e NVM persistentes. Preparam OSDSYS, PS2LOGO e módulos dos discos antes da sessão; traduções ausentes continuam erros explícitos, sem reiniciar o console para aprendê-las. `Jogar` conserva o caminho direto e fechar a janela encerra a sessão.

Windows x64 Release, RTX 4070/paraLLEl-GS Fidelity, BIOS USA `6d23d001daf2a0fa…`, SCPH-70012:GH-032-22, NVM virtual: boot vazio, Browser original, inserção pelo launcher com ícone azul original, início do Super Bust-A-Move SLUS-20115 até partida 1P, RESET com disco e ejeção/RESET até Browser/System Configuration foram exercitados no mesmo processo (`38aacb2319777d55…`). `Ligar console com disco` iniciou o jogo automaticamente por OSDSYS → PS2LOGO, sem seleção no Browser; a alternativa direta pelo launcher chegou ao menu original. Os dez testes focados de console, AOT EE/IOP, codegen, RPC, CDVD/DMA e cartões passaram; os patches SDK 0216–0227 estão verificados no lock. WASAPI permaneceu habilitado, com PCM não nulo; isso não certifica qualidade de áudio ou desempenho. ROMs/NVM importados mantiveram seus hashes; cartões não foram restaurados nem substituídos.

DVD5 SotC SCUS-97472: o patch SDK 0228 corrige `sceCdSync`/`sceCdSyncS`, que informavam conclusão antes da resposta real do RPC CDVD nativo. A espera usa o scheduler existente, distingue NCMD/SCMD e só termina após o callback; reset/cancelamento acorda a espera com erro. A regressão falhou no controle anterior e passou com a correção; os dez testes focados de memória, microVU/worker, RPC, módulos, console, CDVD e cartões passaram. Com BIOS/NVM Europa anteriores (`d6653f4e93be2f6f…`, SCPH-70004:GH-032-11, NVM `5c3c7a9493f2addd…`, nativo `c7446c858177de58…`), o menu e a abertura foram observados e o mantenedor confirmou partida e movimento com controle físico. Super também foi confirmado pelo mantenedor. Isso não certifica desempenho, fases posteriores ou o percurso console → SotC após esta correção.

Browser USA: o mantenedor encontrou “Formatting failed” no cartão persistente 1. A investigação em estado isolado conseguiu formatar NAND totalmente vazia e uma cópia do cartão após a falha, inclusive sem rastreamento; uma nova sessão leu o resultado com 7.998 KB livres. O rastreamento temporário foi removido e os cartões persistentes não foram restaurados, formatados ou substituídos nas tentativas do agente. A falha inicial permanece sem causa confirmada: não há imagem do cartão imediatamente antes dela para reproduzir a mesma condição. O mantenedor autorizou o commit com essa pendência registrada; não considerar esses testes uma correção da falha nem autorização para sobrescrever o cartão original. DVD9 continua recusado explicitamente por falta de geometria de duas camadas; outras revisões de BIOS e plataformas não foram certificadas por esta validação.

## Atual — Killzone: gameplay alcançado; ruído de áudio e névoa corrigidos, desempenho pendente (09/12/2026)

SCUS-97402, Windows x64 Release, RTX 4070, paraLLEl-GS Fidelity e microVU: a abertura e o menu originais foram conferidos; a primeira cena 3D com arma/HUD foi observada e o mantenedor confirmou movimento e gameplay com controle físico (executável `04f308bdb3ba`). Os patches SDK 0187–0198 corrigem preparação de branches não suportados, bind LOADFILE da ROM, DMA reverso VIF1/GS, consulta CDVD de mudança de mídia, duplicação/ordem de exports e endpoints RPC, NOWAIT com conclusão real e invalidação após reset, cache de bindings entre consoles e conclusão de interrupções antes da retomada de threads acordadas. Respostas RPC nulas, síncronas e NOWAIT, preservam o destino; ambos os controles anteriores falharam e os seis testes focados passaram após a correção. O D-bit usa o patch PCSX2 travado; as decisões de conexão GS, consulta CDVD e NOWAIT estão em ARCHITECTURE. As regressões focadas de memória, microVU/worker, RPC, módulos EE e dispositivo SDL/SPU2 passaram; ainda há entradas indiretas sendo aprendidas pelo fluxo normal de preparação. A primeira fase foi alcançada; o desempenho está baixo e fases posteriores não foram validadas.

Os patches 0200–0201 reconhecem descritores de métodos não virtuais do GCC 2.x e métodos virtuais longos ancorados por duas funções conservadoras em uma tabela contígua. Os controles anteriores falharam nos fixtures; os testes `sdk-recompiler-incremental` e `sdk-ee-module-codegen` passaram, incluindo rejeição de padding, dados, delay slots e tabelas sem âncoras suficientes. Ambos ampliaram o catálogo real; os quatro métodos virtuais que interromperam a preparação passaram a ter donos nativos reconhecidos. O fluxo normal aprendeu a entrada adicional da transição e chegou ao gameplay. O log registrou limite de cache microVU, seguido de pausa e retomada relatadas pelo mantenedor; isso ainda não demonstra a causa do FPS baixo contínuo.

O patch 0199 corrige `sceMcGetDir` com nome exato de diretório: retorna o próprio diretório, em vez de seus filhos. O controle anterior falhou na regressão de perfil vazio; a correção passou junto dos sete testes focados, incluindo I/O do cartão. Na sessão real corrigida, o perfil foi aberto e seus arquivos lidos, sem recriar ou formatar o cartão; a campanha avançou à primeira fase.

O mantenedor relatou ruído forte no headset. As sessões seguintes usam somente os drivers SDL `dummy`/`disk`, sem saída física e sem alteração do volume do Windows. A captura PCM demonstrou repetição exata de 28 amostras; duas vozes repetem um bloco que já chega assim por DMA da RAM IOP. Causa: DMA do scratchpad com MOD=2 (interleave) era concluído sem transferir, então o ADPCM enviado era dado antigo do scratchpad e as vozes de stream ficavam presas num bloco com loop próprio. O patch 0232 implementa o interleave (TQWC/SQWC, nos dois sentidos); o controle anterior falhou no `sdk-memory`. Com driver `disk` (105 s), repetição de 28 amostras 0,9971 → 0,0001, contadores de DMA avançando e pico ~22.000 com ADPCM real. Escuta em fone não foi feita.

O alvo diagnóstico `ps2n-gs-replay` reutiliza o parser e o renderer upstream, sem executar EE/VU. `PS2N_GS_CAPTURE=<caminho.gs>` arma uma captura no Vulkan normal quando `<caminho.gs>.trigger` existe; grava dois limites distintos de apresentação, com teto de 64 MiB, e publica o arquivo somente ao concluir. Readback GS e mutações diretas de VRAM deixam uma captura parcial explícita. Os testes Vulkan assíncrono/síncrono passaram, incluindo replay/restauração dos 4 MiB de VRAM e rejeição da publicação incompleta. O patch gráfico travado inclui entrada por `FILE*` para caminhos Unicode e corrige a contagem EOF/aquecimento do utilitário; a regressão `python tests/gs_replay_tests.py out/build/candidate/ps2n-gs-replay.exe` falhou no controle anterior e passou no candidato.

Uma captura real autorizada do gameplay com arma/HUD, controle físico e áudio dummy produziu `out/killzone-run/killzone-gameplay.gs` (13.704.158 bytes, SHA `8153514ebd60`, executável `1e2bc6d50a1f`). Em PowerShell, definir `$env:PGS_SKIP_COMPILATION_TASKS='1'` como no jogo e repetir com `out/build/candidate/ps2n-gs-replay.exe out/killzone-run/killzone-gameplay.gs --iterations 8`: três runs sem jogo/build deram 23,264–28,591 ms por VBlank do dump, excluindo o primeiro passe. O controle upstream sem essa variável deu 34,419–35,758 ms, mas ativava compilação em massa e não equivale ao padrão do jogo. Incluem restauração/sincronização; os limites não são certificados como vblanks guest consecutivos. Não medem FPS do jogo, EE/VU, apresentação da janela ou áudio; não há ganho de FPS demonstrado; a comparação inicial não incluía hashes de pixels. O amostrador existente foi executado separadamente por 6 s com MAP conferido: a thread principal ficou em 73% de um núcleo, com 77,6% das amostras em DLLs do host; as cadeias heurísticas de pilha não certificam o chamador nem a causa. Metadados, perfis e medidas compactas estão na mesma área local. A janela encerrou após solicitação do supervisor e o guest retornou, com código final 1; não certificar encerramento limpo. Próximo passo: separar execução GPU, driver e restauração do replay antes de otimizar o componente compartilhado; o custo EE/VU do jogo permanece sem atribuição nesta captura.


O replayer agora oferece `--verify` (hashes RGB e dos 4 MiB de VRAM) e `--timestamps` (tempos existentes do renderer e envio/espera/restauração); verificação é separada do benchmark. A alternativa de descriptor buffers foi mais lenta e foi retirada. O patch Granite `0001-refresh-budget-after-collection` elimina a consulta duplicada quando não há coleta, preservando consulta inicial, refresh após coleta e erros. O controle anterior falhou; os dois modos Vulkan e o CLI passaram, incluindo pressão de orçamento simulada. Controle e candidato mantiveram hashes iguais nos seis limites comparados do Killzone.

A/B inteiramente offline: oito runs curtos foram inconclusivos; doze runs alternados de 128 passes deram medianas de 23,982 contra 24,005 ms por limite, praticamente iguais. CPU total dos processos, incluindo abertura/aquecimento: 6,008 contra 5,477 s (~8,8% menor), com carga externa não isolada. Não certificar ganho estável de FPS. Dados em `out/killzone-run/budget-long.json` e `budget-equivalence.json`; o nativo `f9146e1524f5` foi relinkado sem executar o jogo. O dump não contém estado EE/VU para atribuir a performance completa do título.

O adaptador microVU1 agora comunica `SetStartPC` em MSCAL, como o caminho VU0, preservando a entrada em MSCNT. Antes, entradas distintas disputavam a lista de programas; o controle falhou na regressão de entrada, e os cinco testes microVU/interpretador/memória/worker passaram. Na sessão `a1ca333f24fc`, houve três limites de cache em 680 s, contra treze em 895 s anteriores, com cenas/carga diferentes; o mantenedor percebeu melhora nas pausas. Ainda não há eliminação certificada dos congelamentos: o gameplay medido permaneceu aproximadamente em 20–33 vblank/s, abaixo do relógio normal. O patch SDK 0202 mantém registradores locais nas leituras puras de Count, sem alterar ciclos/eventos; o controle falhou, os dois testes de geração passaram e o fluxo normal regenerou/recompilou o nativo `65b7469c03cd`. Nesse último, oito amostras de gameplay em 40 s ficaram em 25,3–34,9 vblank/s, sem build/profiler; a execução completa de 320 s não registrou limite de cache. Cenas e carga externa não foram fixadas entre versões, portanto não atribuir ganho percentual ao patch.

O perfil seguinte (`65b7469c03cd`, 8 s) encontrou limpeza do scheduler do interpretador VU0 em 3,2% das amostras EE, mesmo com microVU ativo. O patch 0203 mantém essa limpeza somente quando o interpretador é selecionado; a importação completa do estado arquitetural e o limite de ciclos permanecem iguais. Build incremental e os três modos `sdk-memory` passaram. O nativo `62a9449d97aa` voltou ao gameplay; oito amostras em 40 s deram 22,7–29,0 vblank/s e zero limites de cache no intervalo. Não houve ganho de FPS demonstrado entre cenas/carga variáveis; não atribuir a esse patch a melhora anterior relatada pelo mantenedor.

O dump adicional `killzone-artifacts.gs` (28.169.412 bytes, SHA `0e90d938010d`) reproduz offline a névoa/poeira com contornos relatada pelo mantenedor. `--frame-output <arquivo.ppm>` exporta somente o segundo limite do primeiro passe, recusa sobrescrita e habilita verificação; o fixture confere pixels, hash e caminho Unicode. Causa: as camadas são leques com STQ cujo Q muda de sinal entre vértices e T = Q, logo v = 1,0 (borda transparente da textura); o `triangle_setup` do paraLLEl-GS tomava o módulo de Q por vértice, invertendo T/Q no vértice de sinal oposto e varrendo o interior da textura. O patch gráfico 0003 interpola STQ com sinal, como o PCSX2; o 0002 atualiza o XYOFFSET em cache ao restaurar registradores (replay). Os dois controles anteriores falharam em `parallel-gs-device`. No limite exportado, pixels com diferença > 8 contra o renderer de software do PCSX2 caíram de 84,84% para 0,01%, sem remover as camadas. Ainda não conferido ao vivo na mesma cena.

Desempenho (disk, 110 s, `PS2X_PERF_LOG`): logos ~58,1 vblank/s; abertura ~55,3 vblank/s com 27,5 imagens novas/s (vídeo de 29,97). A `GameThread` (EE, IOP e SPU2 juntos) usou 63% de um núcleo; 25,5% das amostras esperavam na contrapressão de áudio (`kTargetFrames`), que amarra a emulação ao relógio do dispositivo; sob `disk` esse relógio é o sono do driver, então números absolutos subestimam um dispositivo real. A/B rejeitado: aceitar até 8 períodos de atraso no VBlank manteve ~55 vblank/s e elevou underruns (+0 → +42.753). O patch SDK 0237 leva o VBlank do escalonador EE de 60,00 Hz para o campo NTSC (1001/60000 s), já usado por IOP, CD, MPEG e pelo timer HBLANK; PAL (50 Hz) continua sem tratamento. microVU: 64 MiB por VU como no PCSX2, sem limite de cache em seis execuções de ~110 s.

## Atual — tempo de build dos jogos (09/12/2026)

Windows x64 Release, MSVC 19.44, Ninja 1.12, até 1.024 grupos unity EE por jogo. O tempo ia para o backend do MSVC (`c2`) e para a reconfiguração. O patch SDK 0233 grava os grupos unity EE/IOP diretamente, em vez do modo `GROUP` do CMake, que era quadrático, e procura o Python uma vez: a reconfiguração caiu de ~7 min para ~42 s. `39d8c23` pré-compila os headers do runtime de cada jogo. O patch SDK 0234 mantém inline só a RAM (`< 0x10000000`) e seus espelhos sem cache (`0x20000000–0x3FFFFFFF`), onde `Ps2IsSpecialAddress` já é falso. A classificação, a chamada ao runtime e a cópia de acessos que cruzam o fim da RAM, inlinadas em todo acesso desde o 0146, passam para funções fora de linha; kseg0/kseg1 e endereços especiais ganham uma chamada. `console-session` confere espelhos, scratchpad e fim da RAM; desviar o scratchpad para a RAM ou copiar metade do acesso falhou.

CPU somada das unidades EE, antes → depois (build do alvo depois): Killzone 37.467 → 15.395 s (~37 → 15,5 min); Simpsons 34.708 → 18.229 s (18,6 min); SotC, com três bibliotecas de módulos, 27.248 → 12.610 s (12,5 min); GoW 18.769 → 7.779 s (26,4 → 9,2 min); Super 8.766 → 2.087 s (4,8 min). Os valores anteriores vêm de builds antigos na mesma máquina, sem controle de carga; isolando o 0234 na mesma sessão, GoW foi de 15.420 para 7.779 s e de 1.007 para 552 s. Resta a cauda: cada função gerada tem um `case` de retomada por instrução, e `sub_0030CD98` do Simpsons (1.146 casos) leva 680 s sozinha. Mudar essa estrutura do codegen exige validação do mantenedor.

Em jogo (disk, `PS2N_VU1_THREAD=1`), dois builds novos do GoW, só com o 0234 de diferença, alternados 4 + 4 vezes, mantiveram 58,0 vblank/s, e a GameThread caiu de 5,52 para 5,37 ms/vblank. A perda de 0,1–0,2 vblank/s contra um binário mais antigo aparece também no build novo sem o patch. SotC, Super e Simpsons contra binários de 05–07/12: sem erros, capturas iguais (uma do Super com 0,09% de pixels > 8) e repetição de 28 amostras ≤ 0,0003. No carregamento do Simpsons, 12,5 → 10,8 vblank/s; ali os helpers do 0234 somam 1,0% das amostras da GameThread, então a diferença vem de outras mudanças desde 05/12 (não bisseccionadas). O maior ponto é o `std::unordered_map` dos registradores de I/O (8,8%). Os 40 testes focados passaram.

Retomada (patches SDK 0235 e 0238): um JALR não resolvido é chamada; seu destino passa pelo dispatcher do runtime, que reporta alvos não registrados, e o retorno já é entrada. Só um JR não resolvido promove todas as instruções da função a entradas. O 0238 segue o limite de tabelas `-O0` por cópias de registrador e pela recarga do mesmo slot da pilha (desistindo em chamada, escrita da base ou store por ela) e ignora `jr $zero`. Os controles anteriores falharam nos testes do analisador; as 26 falhas antigas de `ps2x_tests` continuam iguais. Simpsons: funções em modo de registradores locais 14.978 → 17.043 de 17.135, `case`s de retomada ~1,1 M → 86.650. Preparação completa (`ps2n build`, com regeneração), antes → depois: Simpsons 18,6 → 7,7 min (CPU 18.229 → 6.450 s); Killzone ~15,5 → 8,8 min (15.395 → 6.047 s); GoW 9,2 → 4,3 min (7.779 → 3.540 s); SotC 12,5 → 8,7 min. No Super, as promoções caíram de 23 funções (44.638 entradas) para 5 (426), CPU EE 1.997 → 1.725 s, e a maior unidade de 254 para 86 s; o tempo total de um build limpo não foi medido. Restam GoW `sub_002A5B20` (11.768 entradas, JRs decodificados de dados dentro da função) e 60 funções do Killzone.

Limites por fluxo de dados (patches SDK 0265 e 0266, 18/12/2026): uma função só tem o JR provado se todos os seus JRs lerem de tabela com índice limitado, a partir de todas as entradas que o programa pode usar (premissas no cabeçalho `jump_table_bounds.h`). As que ficam com todas as instruções como entradas levam as duas formas no arquivo gerado: locals para o MSVC e clássica com barreiras para os demais. Funções promovidas, antes → depois: Black 15 → 5, GoW 6 → 5, SotC 1 → 0; Killzone 30, Super 2 e Simpsons 4 sem mudança. Restam, sem limite comprovável: Black `sub_002B7550` e `sub_0028C728` (a pilha escapa para chamadas), Black `sub_00292168`/`sub_00292BE4`/`sub_00292DCC` (troca de contexto), GoW `sub_002A5B20` e o resto do GoW, e os do Killzone, Super e Simpsons. A maior unidade EE isolada: clang 183 → 48 s (GoW 512), MSVC 94 → 59 s (CPU).

Registradores de I/O (0236): tabela plana de 64 KiB no lugar do `std::unordered_map`, com a mesma semântica de presença, testada em `sdk-memory`. Simpsons, 3 rodadas alternadas de 90 s: carregamento ~9,6–11 → 10–11 vblank/s; janelas seguintes, média das medianas 30,0 → 35,1 (ruidoso); zero alvos ausentes e zero underruns. A regressão de carregamento 12,5 → 10,8 vem do worker VIF1/VU1, padrão desde 05/12: no mesmo binário, `PS2N_VU1_THREAD=0` dá 14–14,8 vblank/s e `=1` dá 12–14; `ps2vif1worker::sync` em acesso a GIF/VIF1 e no início de MFIFO soma ~16% da GameThread. O patch SDK 0239, aprovado (ARCHITECTURE), põe o dreno MFIFO na fila da worker; o EE só espera quando há dependência real. Simpsons, 3 rodadas alternadas de 90 s: carregamento 10,2–12,0 → 12,2–20,2 vblank/s, terminando ~5 s antes; Killzone, 2 rodadas: abertura sem queda abaixo de 56 (antes 48,5–53 no vídeo); zero underruns. O 0235 tinha removido uma entrada que só existia por acidente: o Killzone retoma uma thread em `0x2f71d0`, função colada em `sub_002F6B90` depois de `jr $ra`. O 0240 registra o código após um salto incondicional, o delay slot e o padding quando nenhum branch da função o alcança. Preparação completa do Killzone: 595 s; Simpsons 87.508 casos (+858). Sessões de 90 s dos cinco jogos: zero alvos ausentes, erros ou underruns. No GoW, a queda para ~42–47 vblank/s é o vídeo de abertura (IPU e `sub_00271F48`, não regenerada), e aparece em momentos diferentes entre execuções. Killzone (abertura/menu, sem controle): igual antes e depois, ~60 e ~58,1 vblank/s.

## Atual — Browser original: NVM persistente e quatro regiões navegáveis (06/12/2026)

O modo explícito `--virtual-nvm`, aprovado pelo mantenedor, mantém uma EEPROM por ROM/perfil/origem, com gravação atômica e exclusão entre sessões; dumps importados continuam intactos. Em Windows x64 Release/RTX 4070, paraLLEl-GS Fidelity, WASAPI habilitado e VIF1 padrão ligado, as revisões 2.00E/SCPH-70004, 2.00A/SCPH-70012, 2.20J/SCPH-90000 e 2.20H/SCPH-90006 abriram menu, Browser/cartão, informações do save, configurações, editor do relógio e opções do driver com pad de teste. Reinícios preservaram a configuração; a associação europeia ao dump real foi restaurada e seu menu PAL/alemão revalidado. Os dez testes focados passaram; cinco ROMs e quatro NVMs originais conservaram os hashes. Escuta, controle físico em todas as regiões, gravação do relógio, copiar/apagar/formatar, DVD e boot de disco não foram certificados nessa matriz.

Os patches SDK 0211–0213 cobrem a persistência MECHACON e dois padrões de switch raw; metadados locais de preparo conservam os demais destinos comprovados por revisão. O patch 0214 encerra o worker VIF1 antes dos dispositivos; o backend GS envia os comandos pendentes antes de aguardar a GPU. O controle anterior exigia término forçado após 15 segundos; as sessões finais europeia, americana, japonesa, asiática e a abertura chinesa fecharam com código 0. Após aprovação do mantenedor, o patch 0215 conecta `MODLOAD` 7 (`LoadStartModule`) ao carregador IOP existente e preserva a classificação original de caminhos no ordinal 15; argumentos, ID e resultado real da inicialização são distintos. Os testes IOP RPC/AOT passaram, incluindo resultados residente/não residente e inicializador interrompido; o Browser europeu e a leitura do cartão foram revalidados com o mesmo runtime, com saída 0. Na 1.90C/SCPH-50009, o `HDDLOAD` original agora inicia e registra o RPC `0x12`, mas a cadeia ATAD/XFLASH/XFROMMAN ainda falha: DEV9 é lido como zero, ATAD não registra seus exports, o import `atad:11` não atendido devolve zero e XFROMMAN atinge BREAK de divisão por zero (`epc=0xe5d1c`). Não há certificação do Browser chinês. Também falta o dump ROM2 chinês correspondente (fonte GB18030); a pasta só contém ROM0 de 4 MiB, e ADDROM2 informou diretório ausente. A validação chinesa foi adiada pelo mantenedor para priorizar o launcher; os bloqueios de entrada e de dispositivo/import permanecem registrados. Não fabricar presença, geometria nem sucesso de RPC.

ROM SCPH-70004:GH-032-11 (`d6653f4e93be`), Windows x64 Release, SDK travado, Vulkan Fidelity: o menu original OSDSYS/Browser apareceu e o mantenedor confirmou som pela saída WASAPI e navegação com controle físico. Não é reset integral do hardware. O patch 0204 corrige por identidade/bytes verificados o laço CLEARSPU que excedia seu buffer e zerava uma instrução de SECRMAN; 0205 entrega os callbacks VBlank ao XPADMAN original no mesmo IOP. Os três testes IOP passaram. ROM/NVM originais conservaram os hashes; o rastreamento temporário de escrita foi removido.

A tabela de transição em `0x2c3a70` teve seus 18 destinos distintos verificados e declarados na preparação do payload original. O nativo `421378b01281` ainda fechava ao entrar por esgotamento das pilhas de invocação EE, reproduzido também no fixture headless. O patch 0206 reutiliza slots desocupados, preservando contextos ativos/pendentes e os limites existentes; 32 threads com callbacks aninhados passaram em `sdk-ee-module`, mantendo duas pilhas e a memória dos pais. O nativo seguinte `ce9fd88c14e3` deixou de fechar imediatamente, mas a transição ficou sem tradução em `0x244e18`.

A causa desse último destino foi identificada no preparador compartilhado de imagens raw: um spill SD no delay slot do guard impedia reconhecer a tabela limitada. O patch 0207 aceita spills SW/SD relativos a SP sem clobber de registradores; a regressão falhou antes e passou depois, verificando destinos, gravações preservadas e rejeição de stores por bases arbitrárias/loads que alteram o índice. O nativo `17b00d5e9629` abriu o Browser e mostrou o Memory Card original. A preparação existente declarou o callback SIF `0x25e658` e os métodos da tabela `0x29b440` (`0x239448`/`0x238d68`), todos verificados no payload. Com o nativo `d9011e53c162`, o teste automático pelo canal de pad existente abriu duas vezes o Browser e o conteúdo do cartão, mostrou o save Killzone, alternou a seleção e voltou ao menu original, sem destinos ausentes ou falhas de runtime durante a navegação. Windows x64/RTX 4070, paraLLEl-GS Fidelity, áudio WASAPI; o mantenedor já confirmou som/controle físico no menu. O segundo item é rotulado “Defekte Daten” pelo Browser; nenhuma operação de escrita, exclusão ou formatação foi feita. A janela fechou por solicitação do supervisor, com código final 1; encerramento limpo ainda não certificado. Sessão normal sem entrada de teste reaberta para o mantenedor. Outras revisões e operações de gerenciamento do cartão não foram validadas. Evidências limitadas em `out/browser-current`. O ruído do Killzone permanece separado e não justifica silenciar o Browser.

Configurações, ajuste do relógio e “Triângulo → Versão”: a preparação do mesmo payload foi ampliada com callbacks verificados nas tabelas e nos oito registros de componentes, incluindo os quatro defaults originais. O mantenedor confirmou o relógio funcionando. O nativo `1016110015ee` abriu duas vezes a lista original de versões; seleção entre componentes e retorno ao menu foram conferidos com GPU real, áudio WASAPI e canal de pad diagnóstico, sem novos destinos ausentes ou esgotamento de pilhas. O canal de teste foi retirado para a sessão física. A aplicação das opções avançadas e outras revisões não foram validadas. A consulta `rom1:DVDID` falhou nesta configuração de entrada; dados de DVD/rede e o syscall `0x4f`, ainda não implementado, não são certificados por essa navegação.

O patch 0208 reutiliza na preparação raw a descoberta existente de endereços de callbacks, limitada às instruções alcançáveis e repetida até estabilizar. Exige consumo do ponteiro e evidência de entrada; trata NOPs de alinhamento e rejeita dados confundidos com código. Os controles anteriores falharam; regressões raw e ELF passaram. No mesmo payload, a análise encontrou automaticamente 32 funções e 135 entradas adicionais, sem remover entradas anteriores, incluindo os dois destinos que travaram as opções. O nativo `ac8751f5a290` abriu velocidade do disco, mapeamento de textura e escolhas de diagnóstico; cancelamento, retorno, Browser e leitura do cartão foram conferidos na GPU real com WASAPI. Nenhuma alteração de valor foi confirmada. A análise não garante destinos calculados sem evidência estática nem módulos carregados depois; diagnóstico ativo e outras revisões permanecem sem validação.

Opções de save: o patch 0209 reconhece o índice de switch calculado antes do guard, inclusive no delay slot de uma chamada. A análise exige preservação dos dois registradores pelo ABI e rejeita clobbers, stride incorreto e destinos inválidos. O controle anterior falhou; regressões raw/ELF passaram e os cinco destinos de `0x2c55a0` foram descobertos sem entradas manuais. No nativo `17f7d0da2acf`, as informações do save Killzone abriram duas vezes, com retorno ao cartão; o menu copiar/apagar abriu, respondeu à seleção e foi cancelado, na GPU real com WASAPI. Copiar/apagar efetivamente e outras revisões não foram testados.

## Atual — Super: regressão gráfica e fechamento após a primeira fase corrigidos (04/12/2026)

SLUS-20115, Windows x64 Release, RTX 4070, paraLLEl-GS Fidelity: o mantenedor confirmou o fim das piscadas e do tremor. O patch SDK 0184 impede que desenhos posteriores ultrapassem a apresentação já amostrada. O patch travado `patches/parallel-gs/0001-preserve-field-history-parity.patch` preserva os campos da paridade oposta quando a janela pula apresentações e invalida o histórico ao mudar de dimensão; mantém o filtro existente. As duas regressões falharam nos respectivos controles anteriores e passaram após as correções, incluindo Vulkan real com filas síncrona/assíncrona e troca NTSC/PAL. O preparador de componentes verifica patch, árvore base e resultado, preservando alterações locais. Três objetos antigos sem dependências de headers foram invalidados e seus consumidores recompilados.

O fechamento após a primeira fase vinha de uma transferência SIF de 64 KiB para uma alocação de 80 bytes que reutilizava um buraco artificial deixado pelos argumentos temporários de inicialização de módulos. Isso sobrescrevia `RSPU2DRV.IRX` e acionava a proteção AOT, seguida de RPC sem resposta. O patch 0186 coloca `argv` na pilha do inicializador, como MODLOAD, preservando o heap compartilhado, sua granularidade e reutilização, a transferência e a validação AOT. O rastreamento de escritas foi retirado; 0185 mantém o contexto da instrução no erro. As regressões de inicialização síncrona e adiada e de rejeição de argumentos excessivos passaram em `sdk-iop-aot`, `sdk-iop-rpc` e `sdk-iop-codegen`; o controle anterior falhou na propriedade de pilha. Com o executável `50acb4c3e93c`, o mantenedor concluiu a primeira fase sem fechar e ROUND A2 foi conferido em gameplay com controle físico e renderer padrão. A partida ficou aberta sem o temporizador de diagnóstico. Evidências compactas em `out/super-flicker`; as capturas finais de Mode Select não são um controle estático do Game Menu. Outros jogos e fases posteriores não foram revalidados com estas correções.

## Atual — Simpsons: gameplay alcançado; desempenho ainda insuficiente (04/12/2026)

SLUS-20624 (USA), Windows x64 Release, RTX 4070, paraLLEl-GS Fidelity, microVU e SDK `ccc1655` com patches travados: `ps2n run slus20624` chegou à primeira partida, com Homer dirigindo, cenário e HUD visíveis. O mantenedor confirmou gameplay e resposta do controle físico XInput. A entrada de teste foi retirada; não confundir a abertura em vídeo com essa evidência interativa. A chamada indireta observada para `0x373600`, dentro do dono `0x3735f0`, foi registrada na configuração AOT preparada.

A causa demonstrada da tela preta foi o VIF não entregar o I-bit ao INTC: o callback do jogo que envia as texturas não executava. O patch 0180 entrega as interrupções VIF0/VIF1, respeita ERR.MII, preserva a exceção de MARK e pausa/retoma o fluxo por VIS/FBRST.STC. O DMA permanece ativo durante a pausa, inclusive em leituras de CHCR. A regressão falhou antes da correção; os testes SDK de memória, dispositivos e scheduler passaram com `PS2N_VU1_THREAD=0` e `1`. A comparação de VRAM espera o worker antes da leitura.

A lentidão também ocorre antes da partida. O patch 0181 evita zerar o buffer XGKICK de 64 KiB, reservado e nunca usado na VU0. Após aprovação do mantenedor em 04/12, o patch 0182 e o adaptador host passaram a executar microprogramas VU0 pelo mesmo microVU travado da VU1. O estado EE/VU0 é importado e devolvido em cada chamada; código modificado invalida o cache, e o VIF1 anterior é sincronizado antes do acesso aos registradores compartilhados. Os cinco testes focados passaram: VU1 JIT/interpretador, memória SDK, integração microVU e integração com worker VU1. Cobrem registradores, flags, ciclos, alterações de código, janela VU0/VU1, T-bit, limite de 4096 ciclos e nova chamada após esse limite. O D-bit sem suporte é recusado explicitamente. Os sete ps2autotests públicos comparados anteriormente no patch 0180 passaram; não foram repetidos nesta mudança de microprogramas VU0.

Comparação em 04/12, mesmo executável `9c24a57db469` e renderer, alterando apenas `PS2N_VU0_MICROVU=0|1`: menu 3D em 7,0–7,4 com interpretador contra 8,6–9,0 vblank/s com microVU; primeira cena, Homer parado junto de Marge e tutorial, em 9,2–9,4 contra 10,4–10,6. Cada janela tem oito amostras de 5 s, sem builds ou profiler; imagens de menu e gameplay foram conferidas. Copyright e vídeos continuam lentos nos dois modos. São observações ao vivo, sem isolamento da carga externa ou percentual estável demonstrado. `PS2N_VU1_THREAD=1` não demonstrou vantagem na abertura anterior e permanece opcional/desligado. Dados e hashes completos em `out/simpsons-run-fix/measurements-microvu0.json`.

Continuação de 04/12: o patch 0183 expande STMASK uma vez por comando UNPACK e seleciona dados/ROW/COL/proteção com SSE2, preservando o escritor escalar nos demais hosts e nos casos não decodificados. A nova referência `9c24a57db469` ficou em 7,2–7,8 vblank/s no menu e 9,0–9,2 na primeira cena; o candidato `dc14ecd79c36`, somente com essa mudança, ficou em 8,8–10,0 e 11,6–12,0, respectivamente. O VIF1 caiu de 32,6% para 11,4% das amostras EE em perfis separados de 10 s. Mesma cena/tutorial, renderer Fidelity e oito amostras de 5 s por janela, sem builds/profiler durante a medição; a carga externa não foi isolada e não há percentual estável certificado. A regressão ampliada compara memória VU1 e ROW em 16.384 combinações de máscaras, modos, ciclos, wrap e V2/V3/V4-32/V4-5, além dos 624 casos UNPACK existentes. Após restaurar o hash de 0183, os três modos SDK passaram novamente; o executável recompilado teve a inicialização pelo CLI e os backends padrão conferidos sem entrada virtual. A evidência de gameplay é a execução anterior desse mesmo código 0183. Dados em `out/simpsons-run-fix/measurements-vif-mask.json`.

Uma segunda tentativa vetorizou o decodificador 32-bit, mantendo XYXY e o último W. Passou nas regressões e renderizou a primeira cena, mas não demonstrou ganho de ponta a ponta (menu 7,6–8,8; gameplay 6,4–9,4 nesta janela, com maior variação de carga); foi retirada. O SDK voltou ao hash de resultado de 0183, e só o patch rejeitado/resumo compacto ficou na área local de evidências. A redução relativa do VIF nesse ensaio não prova ganho global nem que a carga externa permaneceu igual.

Próximo passo: investigar microVU1 e consultas MMIO repetidas nos custos EE restantes; ainda não há velocidade normal. Após 0183, sampling na primeira cena encontrou EE em 94,8% de um núcleo, microVU1 em aproximadamente 12,6% das amostras e consultas/inserções do mapa de registradores em aproximadamente 6,8%. microVU0 está ativo por padrão em Windows x64/MSVC com microVU1; `PS2N_VU0_MICROVU=0` seleciona o interpretador. Se VU1 microVU estiver desligado, VU0 também mantém o interpretador com aviso para preservar a janela compartilhada. Outros hosts continuam no caminho existente, sem nova validação. As sessões fecharam a janela e retornaram do guest, mas exigiram término pelo supervisor após 15 s; essa recuperação ainda precisa de correção. Demais fases não foram validadas.

## Atual — God of War: menu próximo de 60, navio limitado pela CPU (30/11/2026)

Windows x64 Release sem LTCG, RTX 4070, paraLLEl-GS Fidelity, microVU: menu aquecido em
59,5–59,6 vblank/s. Com os mesmos flags e estado, o desempacotamento VIF1 novo
reduziu a thread mais ocupada de 86% para 80% de um núcleo. Tracing pesado,
amostrador e builds desta tarefa estavam desligados na comparação; carga
externa não foi isolada, a pedido do mantenedor. O alvo continua sendo 60 estáveis.

O mantenedor confirmou o fim das listras na introdução após a correção do alfa
da janela; scanouts compactos e maiores que 640×512 são copiados integralmente.
A fila GS aprovada em 13/11 também atende aos comandos nativos, com cópia dos
pacotes, ordenação, erros explícitos, FP do chamador e campo de vblank capturado.
Notificações raster vazias não são enfileiradas; os desenhos seguem nos pacotes
originais. Os patches SDK 0124–0129 reduzem divisões UNPACK e consultas MMIO;
0130 dá linkage privado aos auxiliares VU gerados; 0131 decodifica formatos VIF
compactos sem passagem escalar pela pilha, com SSE2 opcional e fallback escalar.
As regressões verificam os 624 casos VIF de sinal/máscara/ROW, ciclos e wrap,
frequências e bordas de IRQ dos timers e VRAM/FIFO/scanout Vulkan reais.

LTCG não demonstrou ganho no menu e os flags de iteração foram restaurados.
Uma tentativa de simplificar os clocks dos timers usou mais CPU (91% contra
86% no controle atualizado) e foi descartada, assim como a tabela MMIO maior
e a redução de submissões Vulkan. Um objeto do gravador de GS de 14/11 tinha
zero dependências de headers e um destrutor antigo; foi invalidado e recompilado.
O teste agora inclui esse gravador e rejeitou a duplicata antes da correção;
a auditoria dos 28 objetos consumidores do SDK não encontrou outro caso.
O GoW sem LTCG encerrou com código 0; o jogo com LTCG após essa correção
não foi revalidado. Capturas ao vivo de dois runs síncronos também variaram; não são um oráculo de igualdade byte a byte.

New Game → Hero Normal → navio foi repetido sem intervenção do mantenedor.
Na abertura da luta, com L1 mantido: controle 26,6–29,1; candidato 28,8–29,9
vblank/s, sem builds desta tarefa ou amostrador nesses intervalos. São janelas
curtas ao vivo, não replay determinístico nem prova de ganho percentual estável;
carga externa não foi isolada. Perfis de 10 s: EE ocupa 91–92% de um núcleo,
GS 37–38%. O patch 0133 elimina a montagem de lotes raster descartados pelo GS
nativo (5,6% das amostras EE anteriores), preservando vértices, eventos,
framebuffer preferido e troca de backend. Restam microVU (13,5%), VIF1 (7,9%),
timers (5,4%) e código EE gerado. Ainda não há 60 estáveis no navio.

Pesquisa de 30/11: o upstream PS2Recomp continua no pin. Consultados PCSX2 e o
[ledger do gow-native-pc](https://github.com/Vnnc1/gow-native-pc/blob/main/docs/research/performance-experiments.md),
sem transferir percentuais entre VU/renderer/compiladores diferentes. WPT/ETW na
RTX 4070, candidato `3e8f0e92a26d9920ddf842de9f666aa0eb9101b6b3616ab6a96b564caf513859`,
MAP conferido pelo timestamp PE `6b0e1f90`: abertura com aproximadamente 51% de
um núcleo EE e 46% em espera de prazos; na luta, a janela confiável de 3 s teve
EE em execução por 2974061 µs. Não é espera de GS predominante. As capturas
não perderam eventos; a inicialização global confiável da luta é 1,153 s, por
isso a atribuição final usa 2–5 s. Perfis são intrusivos, sem isolamento de carga
externa; intervalos próximos sem profiler ficaram em 23–25 vblank/s, sem A/B.
2970 amostras EE na janela confiável: montagem DMA em `writeIORegister` tem 86
amostras CRT e 118 kernel (~6,9% somadas), `GSAsyncBackend::post` tem 164 em
kernel (~5,5%) e cópia de memória do microVU tem 98 (~3,3%). A DLL CRT foi
conferida pelo timestamp, com REP MOVSB nos endereços mais amostrados; não
atribuir todo o módulo a memcpy. Priorizar buffers DMA e custo de envio GS,
com comparação da mesma cena; estes custos isolados não explicam o ganho de
24 para 60. O [patch 46 da referência](https://github.com/Vnnc1/gow-native-pc/blob/main/engine/patches/46-gif-zero-copy.patch)
informa transferência/reuso de buffers, mas sua cópia do árbitro representa
apenas 19 amostras aqui. Preservar prioridade, PATH3 mascarado, duração dos
buffers, eventos e erros. Nenhuma nova otimização foi aplicada nesta pesquisa.
Dois ETLs limitados e resumos estão em `out/microvu-resume`; sessões próprias
encerraram com 0.

01/12: 0135–0137 removem custo fixo da thread EE sem mudar estado guest:
slots MMIO quentes do checkpoint em cache, timers BUSCLK/16/256 por deslocamento
(equivalência verificada), buffers DMA/GIF reutilizados, VU1 na imagem para o
microVU operar no lugar (sem 2×16 KB por MSCAL) e fila GS que só acorda o worker
adormecido. Luta do navio, mesmo roteiro de pad (X, X, Start, L1 mantido),
mesma cena conferida por captura: controle 28,2/28,2/25,7, candidato
32,0/32,9/27,8 vblank/s (27,8 e 25,7 com carga externa). Ainda longe de 60:
EE em 93–95% de um núcleo; VU1+XGKICK ~18%, frontend GS ~15%, VIF1 ~10%,
checkpoint/timers ~10%.
0138 (validada pelo mantenedor, desligada por padrão): `PS2N_VU1_THREAD=1` põe
VIF1+VU1 numa thread, como o MTVU; a saída GIF é reaplicada na thread EE na
ordem original e o DMA VIF1 só conclui com a thread ociosa (sincroniza em
GIF/VIF1/memória VU1). Luta do navio: 41,5 vblank/s, EE 89%, VU1 37%.
0139 leva a saída GIF/GS para a própria thread (frontend GS já tem mutex);
0140 adia os timers EE até o próximo evento habilitado ou acesso a registrador
(aritmética exata) e enfileira o DMA GIF/PATH3 na thread na ordem dos kicks;
0141 testa fromIPU antes de chamar serviceIpuDma. Luta: 56,1 vblank/s com
carga externa de 55%; rodadas sob build x360 -j10 deram 48,0 e 42,5 (não
comparáveis). Restam EE ~89% (código gerado ~45%, SPU2/IOP ~9%, checkpoint/
despacho ~10%) e a thread VIF1/VU1/GS em ~79%.
0142: relógio de liberação do IPU também adiado (aplicado antes de todo acesso
ao IPU) e checkpoint por bloco só serve fromIPU/FQC quando há trabalho. Luta:
58,4 vblank/s com carga externa de 76%; EE 74%, com 16% esperando o vblank.
0143 registra game_fps no log de perf. Vídeo da queda do penhasco (IPU/libmpeg):
0144 entrega handlers DMAC de fromIPU/toIPU no checkpoint (antes só no próximo
store guest; vídeo travava em ~6 quadros/s); 0145 scratchpad direto em
Load/Store; 0146 força inline dos acessos de memória no código gerado (MSVC
não inlinava; recompila o jogo todo, use -j 6 por falta de heap); 0147 cache
dos registradores fromIPU/toIPU; 0148 cache de overrides por alvo de chamada;
0149 drena saída IPU em blocos por página; 0150 CSC RGBA32 SIMD (igual bit a
bit ao escalar em 20k macroblocos). Vídeo: 33–36 → 54–58 vblank/s, imagem
conferida por captura. Agrupar o serviço IPU por 64 ciclos (+2) foi descartado:
atrasa a saída um macrobloco (sdk-memory). Blocos defeituosos na queda já
existiam antes de 0146. Resta checkpoint por bloco (~6%) e libmpeg do jogo.

02/12 Shadow: 0157 faz sceCdSearchFile achar o LSN real no ISO (NICO.DAT era
lido errado e dava panic em `_iosMallocAlign`); 0158 lê da RAM os imports que o
linker do jogo religa ("EE AOT code changed"); 0159 traz módulos EE relocáveis.
`ps2n prepare` acha os arquivos xff2 do disco (KERNEL/MANAGER/GAMECORE.XFF), liga
cada um offline e traduz como módulo relocável. Endereço de código vira literal +
delta do módulo; HI16/LO16 são lidos da RAM; o runtime liga o módulo na base que
o loader escolher. O link offline bate com a RAM capturada; só diferem imports e
acessos ao .bss. Sem sessão de aprendizado; captura `ee-load` fica para dev.
0160: VF0 vale (0,0,0,1) em todo contexto EE; threads começavam com VF0=0 e o
Shadow mandava matrizes zeradas ao VU1 (tela cinza). Decisão do mantenedor
(02/12): código de módulo EE é conferido só na entrada da função (0161), não
por instrução. 0162 resolve módulos ligados por tabela densa; 0163 deixa alvos
de branch como rótulos na imagem crua, em vez de quebrar a função em blocos.
0164: sceTty* sem host DECI2 respondem como console de varejo. `ps2n` declara
como entradas do ELF os símbolos ABS que os xff2 importam, preserva entradas
aprendidas ao reanalisar e não troca scePad2* por stub: só parte da libpad2
virava HLE e o resto falava com o dbcman nativo; o GoW parava ~100 s na tela legal.

0132 compartilha a entrada de teste existente entre HLE e padman IOP.
`PS2N_TEST_PAD_INPUT` lê botões hexadecimais ativos em zero de um arquivo;
sem a variável não há thread de leitura. Bloqueio de leitura de 600 ms recuperou
o canal; remover o arquivo restaurou o controle físico. Combo de oito hits e
Power Up → luta foram observados. A entrada AOT ausente `0x1b5930` foi aprendida
na configuração desta revisão, corrigindo a tela preta ao abrir Power Up.
Nove regressões focadas passaram, incluindo GPU real síncrona e em fila,
VRAM, eventos/vértices, framebuffer, troca de backend e pacote pad. Áudio ouvido,
controle físico e saves não foram certificados; houve underruns SPU2. Próximo:
medir sem carga externa, decidir se `PS2N_VU1_THREAD` vira padrão, e validar áudio/persistência. A nota de 14/11 é histórica.

## Atual — Super Bust jogável no PS2Recomp fixado (13/11/2026)

As seções abaixo descrevem o runtime próprio removido e são histórico.
Contrato e estado vigentes: `docs/ARCHITECTURE.md`, seção Diretriz.

1. Velocidade do Super na partida (~62%): medir se o EE espera o raster de CPU em
   FINISH (`GSSyncReason::Finish`). Acelerar o raster medido ou sinalizar
   FINISH/IRQ quando a thread GS o alcançar, sem relógio acelerado.
2. paraLLEl-GS: comandos e VRAM já iguais ao CPU; corrigir o scanout preto
   das telas iniciais e a perda de dispositivo após readback local→host.
3. BIOS (15/11): RESET `rom0:UDNL rom0:OSDCNF` inicia os 39 módulos,
   com kernel/HLE compartilhado e dispositivos originais AOT. PRId 0x1F,
   descarte de módulos não residentes e alias HEAPLIB superaram os bloqueios
   anteriores. Callbacks `loadcore:20` preservam GP/prioridade/ordem/reset;
   o [EESYNC original](https://github.com/ps2dev/ps2sdk/blob/master/iop/system/eesync/src/eesync.c)
   agora publica BOOTEND por `sifman:24`, com semântica SMFLAG de set e
   MSFLAG de clear. `GetSystemStatusFlag` fornece um evento real; REBOOT
   deixa de chamar `modload:4` sem pedido. Testes AOT de callbacks, falha e
   primitivas SIF passam. Corrigida a escrita EE de SMFLAG (clear):
   Bootstrap retomável usa threads/relógio IOP existentes; SIFINIT espera
   MSFLAG 0x10000 e CMDINIT espera o pacote EE real. O HLE EE anuncia prontidão
   após armar SIF0 com RAM válida, preservada no reboot apenas do IOP.
   Sessão BIOS de 30 s: os 39 módulos concluem, EESYNC publica BOOTEND,
   SifIopSync e CMDINIT avançam. Protocolo RPC nativo no HLE aprovado:
   bind/call/end usam filas/servidores originais e SIF0 real, com regressões
   de ausência de servidor, payload, polling, backpressure, falha e reset.
   BIOS real executa bind e primeira chamada do CDVD; callback RPC_END EE
   `0x270548` preparado. Próxima fronteira: tabela de saltos do formatador
   do firmware (JR em `0x268EE0`, tabela em `0x2C7CB0`, 89 entradas) não
   descoberta pela preparação; destino `0x268FD4` permanece sem entrada AOT.
   Referência: [PS2SDK sifrpc.c](https://github.com/ps2dev/ps2sdk/blob/master/ee/kernel/src/sifrpc.c).
   Sem imagem/navegação do Browser.
   `ioman:7`/write permanece sem tratamento.
4. God of War (14/11, Windows x64/GS CPU): o patch 0061 descobre callbacks em
   `.data` executável sem dividir delay slots. O 0068 implementa `sceSifSetDmaIntr`
   (sifman:32), pelo qual o DBCMAN entrega o estado do Pad2 ao EE: o aviso de
   DualShock 2 some. O 0069 faz JR/JALR da VU1 lerem o VI atual (só desvios
   condicionais usam o valor anterior, como `_vuJR` e `mVUanalyzeJump` do
   PCSX2): o alvo de `JALR` deixa de ficar obsoleto, somem os XGKICK
   `0xfffffffb` e os cortes de orçamento, e o menu (logo, "New Game") aparece.
   Próximo: entrar em New Game e chegar ao gameplay. Super Bust sem regressão
   ("Now Loading" no quadro 1140, como antes). Descartados: cache de textura
   do GS, V2/V3/V4-5 do UNPACK, troca TOPS/DBF e orçamento VU maior.
   Velocidade no menu (14/11, vsync EE por segundo de host, 60 = real):
   GS CPU + VU1 PS2Recomp 0,5; + triângulos em faixas (0074) 0,5, gargalo
   no VU1 exato; `PS2N_VU1_PCSX2=1` 1,2; + `PS2N_GS_BACKEND=parallel` 4,3,
   gargalo no interpretador VU1 do PCSX2 (~1,7 M pares por vsync).
   VU1 AOT nível 1 (0075): `ps2n` grava blocos em `games/<id>/vu1/recorded.txt`
   e gera `blocks_*.cpp` (passo do interpretador com palavras constantes);
   `PS2N_VU1_AOT_VERIFY=1` comparou 9,4 M blocos sem divergência, mas o
   despacho (`PS2N_VU1_AOT=1`) mediu 4,0 vsync/s contra 4,9 do interpretador:
   fica opcional. Próximo: nível 2, resolver stalls/flags FMAC/FDIV/EFU na
   tradução a partir do estado do pipeline na entrada do bloco.
   Menu ainda errado nos dois VU1 e nos dois GS: falta o Kratos (nenhum
   desenho dele chega ao GS) e um triângulo do fogo (vértices em 0xFFFF).
   Prioridade (mantenedor, 14/11): fidelidade do menu → paraLLEl-GS padrão →
   VU1 AOT nível 2. Dump temporário do VU1: o programa em pc 0 (TOP 0x2AB)
   emite PACKED ST/NOP/RGBAQ/XYZ2 sem ADC com x=0xFFF7 (≈−0,6 px absoluto),
   ou seja, o próprio VU1 calcula o vértice fora da tela; VF02.w=−FLT_MAX na
   entrada. Hipótese: dados/matrizes do EE. Auditadas sem erro: vmr32,
   vopmula/vopmsub, vftoi0, vmulq, vabs, vmove, máscaras, ps2_frsqrt/fdiv.
   Próximo: dump com a memória de microcódigo (patch temporário) e seguir o vértice.
   Killzone SCUS-97402 conserva objetos de uma compilação interrompida; reutilizá-los.
   Referência revisada em 15/11: [gow-native-pc, revisão 4152d910](https://github.com/Vnnc1/gow-native-pc/tree/4152d910a67564436db94f4c1b23f7ec4afce9db).
   O patch 43 gera operações vetoriais e conserva VF/ACC em locais; o runtime
   Tobiichi fixado em `engine/runtime.toml` resolve timing por bloco a partir
   das dependências de entrada. Adaptar esses mecanismos ao VURegs/pipeline
   existente, com comparação integral de estado/flags/tempos, dentro do AOT
   nível 2 aprovado. Consultar também o registro de experiências negativas
   (`docs/research/performance-experiments.md` da referência): encadeamento
   com MSVC, inlining e AVX2 não têm ganho presumido. O patch zzz-316 separa
   instrumentação da execução normal sem retirar bookkeeping do console.
   Medição local ainda inconclusiva: a dupla GoW `gow-scheduled-{control,native}-1`
   (mesmo executável `1b04c34d...`, paraLLEl-GS, 90 s; EE 1–1,5 bilhões)
   foi 30,4996 → 35,6792 s (throughput −14,52%). Ela combina AOT e polling IOP,
   portanto não atribuir o resultado a um deles nem tratar o ganho preliminar
   de outra dupla como aceitação. Isolar as mudanças e repetir em ordem alternada;
   +50%, gameplay e equivalência visual continuam sem demonstração.

## Pré-requisito após a remoção do interpretador — 08/11/2026

As seções abaixo partem de checkpoints e janelas do executável híbrido
anterior. Antes de retomá-las, preparar os títulos pelo PS2Recomp
(`ps2n-dev prepare-sdk`) e confirmar que EE, IOP e VU da janela-alvo têm
tradução ligada em `ps2n_core`; onde faltar, registrar o artefato ausente
em vez de continuar por interpretação.

## Shadow — fronteiras distintas verificadas em 07/11/2026

Preservar a recusa estrita de `VSUB` em `0x0122DBC0`, EE 1.980.746.550:
o intervalo certificado cruza zero/sinal. O refinamento tardio de histórico
foi recusado; não escolher bits para continuar esse checkpoint.

O experimento separado `7355f195...` selecionou o carry VU de referência
antes do reset e injeta ELF após firmware parcial. Manifesto, binários,
hashes e checkpoints em `out/sotc-investigation/`. `VSUBq` em `0x1BDEEC`
foi implementada em `c5939dc`; `vu-reference-after-subq.ps2ncp` contém
1.985.757.156 instruções e mantém o cenário próprio. Continuar a investigar
o primeiro bloqueio desse cenário sem promovê-lo a boot original ou gameplay.
As capturas mostram somente o indicador de carregamento; AOT comercial
limitada ao startup, janela final interpretada. Verificar menu, entrada e
áudio antes de afirmar que Shadow roda. Evidências em FIRST-GAME-STATUS.

## Super Bust — prioridade explícita: velocidade original

Concluir a integração visual de `source-frozen-v7` / `collision-core-build`
com AOT local ampliada do menu; a compilação da janela está em andamento.
`45d740e` e `740d56f` preservaram estado, RGBA, PCM e entrada no checkpoint
comercial, mas não demonstraram velocidade original ou áudio contínuo.
O usuário fecha manualmente as janelas: não atribuir isso ao runtime e não
fechar ou reiniciar sessões existentes para medir.

Agrupar mudanças e executar apenas verificações necessárias ao contrato e
medições de lotes relevantes, conforme preferência do mantenedor. Amostrar
novamente o executável integrado antes de escolher outra otimização estrutural.
O laço observado de DMA VIF1 é evidência local, não uma regra por endereço
no núcleo; qualquer agrupamento precisa preservar IRQ, DMA, código, áudio e
fronteiras visíveis. Logs, todos os pares e resultados negativos estão em
RUNTIME-PERFORMANCE e `out/reconstruction/superbust/`.

## BIOS — MAC superado, fechar o Browser

O cenário experimental passou pelos resets FIFO/MAC, descritores, configuração,
PHY e pacote em loopback. `out/bios-browser/loopback-fixed.log` chegou à EEPROM
SPEED sem conteúdo fornecido. A hipótese separada de EEPROM ausente percorreu
seu erro; reset IRQ limpo/linha desconectada permitiram avançar até SCMD 22.

`dev9-irq.log`: IOP `0x24F84` consome o segundo de alarme desconhecido em
`0x1E88E2`. Conectar a opção já existente de alarme desativado e o RTC externo
explícito pela CLI, retomar o ensaio desde o reset e seguir a primeira recusa
até obter uma imagem original do Browser. Usar o novo checkpoint só com suas
identidades/runtime/cenário; preservar os prefixos e registrar todas as hipóteses.
O idle tem oito words AOT verificados, demais regiões usam fallback de referência.

Cinco regressões passaram na fonte isolada. Confirmar CLI atualizada e RTC,
e conferir imagem/estado antes de declarar boot; nenhum teste sintético ou
contador EE substitui o Browser. O caminho padrão ainda mantém o encoder `0x7E`.

## God of War — execução em andamento, 07/11/2026

Usar `out/gow/continuation/source`/`build` e probes com os mesmos headers.
ELF + syscall Sony ExecPS2 7 apresenta a tela Sony em campos 512x223/224.
`1acd0ed` corrigiu XORI no IOP; `7ac61f7`, o recorte entrelaçado ímpar.
Oito testes focados passaram. Menu, gameplay, entrada e áudio ainda pendentes.

`3358cf0` superou GetToc/ReadDvd da primeira camada. Dez testes focados e
quatro integrações em fonte limpa passaram, incluindo checkpoints antigos.
A geometria OTP é entrada diagnóstica, não medição física. Nenhuma regra do
God of War foi inserida no runtime.

`ee-boundary.ps2ncp` é o prefixo válido de 432.416.676 EE. A recusa posterior
foi DADDIU no delay slot em `0x284588`, não ANDI no PC já avançado. `de1710d`
superou-a; cinco integrações limpas, incluindo checkpoints antigos, passaram.

Fronteira de `daddu.log`: MULT `0x283EC8`, total 437.051.708 EE. R4 parcial,
R3 zero conhecido. A candidata de produto zero passou sete testes focados;
verificar `mult-zero.log` e a suíte limpa antes de registrá-la. Continuar até
menu/gameplay; PCM produzido ainda é silêncio. Preservar máscaras/LO/HI e
recusas quando o produto não pode ser provado.

O antigo bloqueio SPU2 em 82 milhões não se reproduz com ABI consistente.
Não corrigir reset com base naquele probe. Boot original continua no encoder
0x7E; no caminho sem injeção, verificar bytes antes de ligar AOT em 0x100008.

## Continuar o cenário reconstruído e medido — 07/11/2026

Há checkpoints novos identificados em `out/reconstruction/superbust/`; não usar
os antigos caminhos do tabuleiro apagado. A otimização IRQ `9aaf0d8` passou
equivalência e cinco pares (mediana −14,24%, um par desfavorável conservado).
As fontes congeladas v1/v3 isolam essa mudança das alterações concorrentes.

As quatro raízes reais adicionais já foram preparadas: 29.795.610 de 30 milhões
agora são AOT. A combinação tem cinco pares favoráveis, 7,14204 → 1,83249 s,
com estado/saídas iguais. Continuar o carregamento headless a partir do novo
checkpoint `scene-expanded-1170m.ps2ncp`; resolver a cena ainda preta antes
de medir a partida. Manter firmware parcial/injeção e hipóteses explicitamente
separados do boot original.
O sampling após expandir o AOT tem apenas 76 amostras e destaca latches/espera
do IOP e timers: obter uma coleta maior na cena alvo antes de selecionar outra
mudança do núcleo. Capturar o próximo produtor GIF e o buffer selecionado;
o scanout foi aceito, mas a imagem continua preta apesar das escritas em VRAM.
Revalidar fontes atuais, saídas e restauração ao integrar os incrementos
concorrentes; este resultado não certifica a HEAD completa nem o launcher.

## Após conectar Play — 07/11/2026

O botão Jogar tenta o reset original com a BIOS ativa e o disco selecionado,
na janela compartilhada, com interpretador/GS software explícitos e recusa
visível. O executável local está em `out/launcher-build/ps2-native.exe`.
Próxima validação: testar os títulos locais por esse fluxo e registrar o
primeiro PC/motivo real; resolver a fronteira compartilhada observada.
Não confundir a tentativa com boot concluído ou gameplay. Não foram retomadas
as sessões comerciais históricas; manifests/checkpoints continuam separados.

## Após reutilização do leitor IPU — 07/11/2026

`SETIQ` com FB/BP não alinhados e `SETVQ` com BP não alinhado já foram
integrados e testados, com código do ps2-web-recomp. Não repetir esta etapa.
O restante da decodificação MPEG continua ausente: selecionar a próxima parte
a reutilizar a partir de uma recusa observada no cenário comercial disponível.
Esta entrega não substitui a recuperação da cena e a nova medição de desempenho
descritas abaixo. Evidência em [REFERENCE-AUDIT](REFERENCE-AUDIT.md#reutilização-efetiva-do-leitor-ipu--07112026).

## Após o cache do interpretador — 07/11/2026

O cache por execução foi implementado e medido no boot experimental reconstruído:
32 milhões interpretadas em 3,20387 → 2,78142 s, cinco pares favoráveis e estado
completo igual, inclusive continuação 10 + 22 milhões. Cinco regressões passaram.
O snapshot e as hipóteses estão em
[RUNTIME-PERFORMANCE](RUNTIME-PERFORMANCE.md#cache-de-decodificação-do-interpretador--07112026).

Para otimizar novamente, partir do novo perfil e do cenário efetivamente
reconstruído; fetch/TLB, execução EE e observação continuam relevantes.
Este checkpoint de boot não substitui o tabuleiro comercial perdido. Restaurar
a cena do jogo com suas identidades antes de atribuir ganho à partida ou ao
launcher. As alterações concorrentes posteriores ao snapshot precisam de
validação própria; preservar seus fontes, cenários e dados.

## Prioridade após exclusão de out — 07/11/2026

O mantenedor confirmou a exclusão de `out/`: os checkpoints/manifestos e perfis
comerciais citados abaixo são históricos e não estão disponíveis. Não iniciar
benchmarks apontando para esses caminhos nem atribuir seus números à HEAD.
A descoberta `observed=` está integrada a `ps2n-dev`, e 120 casos ALU do
ps2autotests já têm comparação independente executável; não repetir esses
itens como implementação ainda inexistente.

Próxima ação: reconstruir um cenário headless válido com as CLIs existentes,
firmware/disco identificados e hipóteses explícitas, salvando checkpoint e
manifesto juntos. O boot original ainda tem a fronteira do encoder 0x7E;
não inventar um estado para saltá-la. Com a cena restabelecida, congelar
Release/AOT, validar saídas, recolher sampling separado e só então escolher
a otimização CPU. Simpsons e Shadow também precisam de seus cenários
restabelecidos antes de alegar avanço nas fronteiras históricas.

## Prioridade após o estudo RECOMP — 07/11/2026

Seguir o [plano priorizado](REFERENCE-AUDIT.md#ordem-de-execução-proposta),
preservando as fronteiras e hipóteses de cada título abaixo. Primeiro integrar
e identificar um baseline único do tabuleiro com as entradas observadas, validar
estado/RGBA/PCM/input e coletar sampling Release com símbolos correspondentes,
em execução separada da medição primária. Os resultados já existentes foram
conferidos: 1,5625226 → 1,5051987 s / 30 milhões em cinco pares; 99,4917% AOT
ainda fica cerca de 15× abaixo do tempo original nessa janela.

Escolher uma mudança estrutural pelo maior custo atual: guard/memória, despacho
ou IOP. Consultar os doadores identificados antes de reimplementar. Em seguida,
adaptar um primeiro lote executável de `ps2autotests` e integrar a descoberta
observada em `ps2n-dev`, reutilizando parser, gerador e partições atuais.
Não repetir otimizações rejeitadas sem nova evidência. Validar o executável e
os módulos efetivamente usados pelo launcher antes de atribuir-lhe ganho.
Nenhuma sessão gráfica foi retomada por este estudo.

## Desempenho de Super Bust-A-Move, sem launcher — 07/11/2026

Prosseguir até medir velocidade original, sem launcher e sem retomar
Computer Use. O conjunto de CPU/GS registrado em `d36a53d`/`0fc491e` passou
26/26 regressões e a janela comercial curta preserva RGBA, PCM e entrada.
Os últimos pares na fonte congelada ficaram perto de 1,55 s para 0,1 s
convidado; ainda não há entrega de tempo real.

A preparação com 1.006 entradas adicionais foi medida: cinco pares
1,5625226 → 1,5051987 s, preservando estado completo, RGBA, PCM e entrada.
A partida roteirizada de 600 milhões/122 campos também preservou essas
saídas; ainda faltam aproximadamente 15 vezes para tempo real. A revisão
9b1a20f com guard normal e traduções reconstruídas passou 26/26 regressões
e comparação comercial de RGBA/PCM/entrada/GS; os hashes completos entre
esquemas diferentes não são comparáveis.
Selecionar a próxima mudança pelo perfil totalmente recompilado em
out/realtime-current-profile-*: sincronizações, interrupções, observação e
GS ainda dominam. A maioria das recusas do horizonte decorre do IOP em
execução. A experiência de observação agrupada piorou e foi retirada.
Preservar todas as amostras negativas, checkpoints e dados do usuário.
Evidências em [RUNTIME-PERFORMANCE](RUNTIME-PERFORMANCE.md).

## Simpsons — pedido atual, 07/11/2026

MFIFO/fromSPR e BC0F/T/FL/TL estão implementados; 34 testes focados passaram
também em fonte isolada. Ainda não existe frame/menu jogável do SLUS-20624.
Preservar as evidências de Shadow e Super Bust abaixo; elas não certificam
o Simpsons.

1. Retomar a investigação em `out/game-first/simpsons-current-before-gif.ps2ncp`
   (EE 293.097.310, PC `0x37DB20`). O início do DMA GIF escreve CHCR=0x105,
   TADR=0x80003000, mas D2_QWC nunca adquiriu valor conhecido. Localizar
   evidência de reset/initialização ou uma entrada completa que o programe;
   não substituir o estado desconhecido por zero no núcleo compartilhado.
   Um cenário separado com QWC=0 fornecido externamente processou um pacote
   GIF/1.048.576 escritas de pixels de limpeza, sem scanout. Depois de 134.279
   instruções, BC0F em `0x37C9F8` depende de CPC5/CPC7 desconhecidos:
   D_PCR valor 0/máscara `0x03FF00E0`, D_STAT `0x00A84047`. Não desabilitar
   a espera ou simular conclusão de canal.
2. O boot convidado sem injeção do ELF tem um cenário separado, com as
   hipóteses explícitas existentes de reset SIO2, controles/energia DEV9 e
   wrap normal SPU2. A janela estrita dentro desse cenário parou em
   EE `0x20A258`, 211.513.413 instruções, ao consumir o bit 7 desconhecido
   de uma resposta em RAM; IOP sem recusa. O último SCMD foi 0x15
   ForbidDVDP, provável produtor a confirmar; seu acknowledgement continua
   não medido. Checkpoints válidos em
   `out/game-first/simpsons-guest-boot5-{100000000,200000000}.ps2ncp`:
   retomar com o contexto do cenário v5, sem repetir o prefixo. Rastrear
   o produtor antes de fixar bits. Evidências `simpsons-dma-verified-boot-wrap.log` e
   `simpsons-dma-boot-origin.log`; fonte e contexto em
   `out/game-first/simpsons-guest-boot-probe.cpp`. Não misturar esse cenário
   com o checkpoint de injeção ou o boot sem hipóteses.
3. Comparar com `simpsons-exec-argv-latest.ps2ncp`: o handler Sony ExecPS2
   e argv0 de BOOT2 foram exercitados, mas a execução ficou no laço do
   kernel após 220 milhões de instruções. Investigar SIF/estado de threads
   antes de atribuir essa fronteira ao DMA observado na injeção direta.
4. Boot original continua dependendo de evidência do encoder 0x7E e
   SYNCV de reset. Validar imagem, entrada e som reais antes de declarar
   jogabilidade; AOT startup, teste sintético e contagem EE não bastam.

Método, hipóteses e limites em [FIRST-GAME-STATUS](FIRST-GAME-STATUS.md).

## Shadow of the Colossus — após 1.011M instruções e checkpoint 1000m — 07/11/2026

- **Estado atingido**: 1.011.216.676 instruções EE (mais de 1 Bilhão!), 126.402.084 instruções IOP, 204 pacotes GIF, mais de 15.403.008 escritas de pixels na VRAM do GS. Novos quadros não-pretos capturados em `out/sotc/frame-1.bmp` a `frame-11.bmp`. Checkpoints válidos em `out/sotc/sotc-700m.ps2ncp`, `out/sotc/sotc-800m.ps2ncp`, `out/sotc/sotc-900m.ps2ncp` e `out/sotc/sotc-1000m.ps2ncp` (59,3MB).
- **Próximo passo operacional**:
  1. Continuar a execução a partir do checkpoint `out/sotc/sotc-1000m.ps2ncp` em direção a 1.100.000.000 e 1.200.000.000 de instruções.
  2. Monitorar os fluxos de áudio ADPCM/SPU2 e novos formatos gráficos conforme a engine avança na introdução cinematográfica do jogo.
  3. Preservar rigorosamente a fidelidade de hardware da Sony PS2 sem atalhos ou hacks de título.

## Desempenho após eventos/TLB — 05/11/2026

`c23188e`: cinco trios do menu mediram 11,341572 → 7,776684 s por
30 milhões; 1,838974 → 1,254745 s por campo. Estado completo, RGBA,
PCM/entrada e ciclos preservados, incluindo interpretação pura, checkpoint
10 + 20 milhões e os dois backends. Vinte testes focados passaram;
`out/launcher-msvc/ps2-native.exe` foi recompilado. Ainda sem tempo real.

Próximo passo operacional: autorização específica para publicar os commits
em `origin/main`, bloqueada pela revisão automática, e conferir a CI dos
seis alvos. Depois, coletar perfil após TLB para selecionar o próximo custo
de memória/execução por instrução. Não reutilizar as antigas proporções
instrumentadas nem ampliar GS sem nova evidência. Preservar os checkpoints
e a fronteira funcional abaixo. [Medições e limites](RUNTIME-PERFORMANCE.md).

## GS GPU — após os sprites texturizados comerciais

`659ab18` completou o caminho comercial do menu com 222 sprites T4, 60 T8
e 12 limpezas rasterizados por Vulkan e D3D12, com CLUT e Z16S reais do
estado capturado. Zero fallback nessa janela; estado completo, RGBA, PCM,
entrada, ciclos/IRQ e continuação 10 + 20 milhões iguais ao controle.
Sprites CT32/24, STQ/filtros comprovados e hipóteses explícitas também têm
regressões. Não registrar texturas ou CLUT como ausentes dessa entrega.

O próximo trabalho de desempenho precisa partir do gargalo medido e repetir
uma coleta estável no cenário atual: a cobertura GPU aumentou, mas as cinco
rodadas tiveram interferência externa e não demonstram ganho total robusto.
O perfil existente apontou sincronização/EE/memória/IOP; investigar suas
chamadas antes de ampliar rasterização, preservando efeitos/entrada/áudio
e medindo campos originais. Triângulos texturizados, AA1/Gouraud e apresentação
direta continuam fora desta entrega; só ampliar após evidência do cenário.

A primeira partida continua não demonstrada; a fronteira interativa é o
menu em `out/game-first/interactive-menu.json`. AA1/STQ já existem no CPU
experimental e não devem ser registrados como bloqueio ainda não implementado.
Preservar os checkpoints e as anotações anteriores abaixo.
A autorização de Computer Use desta conferência
terminou ao fechar o launcher; não retomar outra sessão sem novo pedido.
Evidência e limites em [GS-GPU-TEXTURES](GS-GPU-TEXTURES.md).

## Fronteira ativa — sessão interativa, 05/11/2026

`feed1d8` conecta o launcher Qt ao runtime compartilhado, com checkpoint
completo, GS ao vivo, teclado/XInput e PCM do SPU2. `210c48b` corrige a largura
do painel no Qt 6.4. No Windows, o título apareceu, Enter/Start iniciou a
animação GAME MENU e o mantenedor confirmou ouvir som do jogo. A execução
observada ficou em 0–1 FPS e aproximadamente 0,75–0,88% do clock EE modelado.
**A sessão ainda não oferece velocidade adequada para jogar.**

O mantenedor interrompeu Computer Use com Escape e depois fechou o launcher.
Não retomar controle da janela sem novo pedido. Pausa/retomada/parada,
salvamento, entrada SIO2, RGBA/PCM e equivalência de estado foram exercitados
pelo teste `launcher-experimental-session`; isso não substitui a sequência
manual completa nem comprova gameplay. Nenhum ensaio comercial deve ficar ativo.

Ponto local mais próximo para teste pessoal:
`out/game-first/interactive-menu.json`, com checkpoint completo
`superbust-interactive-menu.ps2ncp`, EE `0x1D2F00`, 12.281.266.633 instruções,
cenário GS 61 já revisado. Originais preservados; ROM0/ROM1/NVM/disco fixados
pelo manifesto. Esse ponto deriva do menu anterior ao Cross, com uma
instrução executada e a hipótese GS existente explicitamente refinada.
O manifesto antigo `interactive-session.json` continua disponível no título.

Próximo trabalho: completar a sequência humana Up/Down/Cross, verificar a
primeira partida por imagem e resposta dos direcionais, e isolar a próxima
recusa real se ocorrer. AA1/STQ já estão na main: dois testes gráficos e uma
continuação de um milhão desde `superbust-before-game-shading.ps2ncp` passaram,
sem recusa EE/IOP. Não registrar AA1 como bloqueio atual nem declarar gameplay
apenas porque essa janela avançou. Não adicionar otimizações sem nova medida
e comparação de estado. Uso, medidas e limites em
[INTERACTIVE-TEST-STATUS](INTERACTIVE-TEST-STATUS.md).

## Fronteira anterior — menu e AA1, 05/11/2026 (histórico)

O KON audível foi superado por síntese real no SPU2 existente. O diagnóstico
alcançou o título e o GAME MENU original: Start abriu o menu, Down selecionou
CPU BATTLE e Up retornou a 1P PUZZLE. Cross iniciou a transição para a partida.
**Primeira partida e gameplay ainda não demonstrados.** Não trocar de título.

Bloqueio atual: GS triangle fan, PRIM 0xC5 (197), AA1=1, ABE=1, FGE=0,
IIP=0. Recusa em EE 0x1CE458, 12.334.693.440 instruções totais /
12.302.276.764 do jogo, 12.334.708.186 ciclos EE. IOP 0xAE94,
contador 1.541.838.523, sem recusa. AA1 exige cobertura de borda, seleção
de alfa e controle de escrita Z; não aceitar simplesmente remover esse bit,
ignorar os triângulos ou declarar a partida iniciada pelo contador.

Retomar de `out/game-first/superbust-before-game-shading.ps2ncp`:

- EE 0x1CE45C; 12.334.692.440 instruções totais / 12.302.275.764 do jogo;
  12.334.707.186 ciclos EE. IOP ativo 0xAE98, contador 1.541.838.398.
- Somente 1.000 instruções até a recusa. Payload SHA-256
  `d36bca69377f93e139b67c4de8ca86d3f672165738de065470b34f81bcb74e5a`.
- Esquema `4d32f9c6e62746ff39398d75d0efb1ae80a7a653a7abb8fb4f4c3a6933ede047`;
  cenário `69cd4ee9ac13c10fb6234909b0bb543c105ec2bffda9fae62901fedda16c43bb`.
  Esse cenário inclui as hipóteses anteriores, UV racional de sprites e
  upload linear desalinhado (modo GS 13); não é boot original validado.
- Preservar os pontos anteriores, ROM0/ROM1, console, NVM e disco fixados.
  Troca de runtime exige revisão e opt-in explícito. Recompilar núcleo,
  AOT e auxiliar juntos: os cabeçalhos inline VU fazem parte do executável AOT.

Próximo incremento:

1. Isolar os vértices e a configuração completa desse fan a partir do ponto
   seguro. Implementar AA1 genericamente a partir da especificação, incluindo
   alfa/cobertura, testes e Z somente nos pixels de cobertura completa.
   Precisão de borda não comprovada deve permanecer hipótese identificada;
   preservar recusa no modo original enquanto faltar prova.
2. Retomar com limite e supervisão após cada correção. Salvar apenas estado
   válido do sistema inteiro e verificar a primeira partida com controles,
   áudio real e frames originais. O menu já tem evidência visual dos botões;
   não repetir bilhões de instruções desde o boot.
3. Preservar equivalência AOT/interpretação com o estado numérico SPU2,
   além de PCM, DMA e IRQ. Noise, sweep, reverb/ADMA audível e ausência de
   IRQ com tráfego não modelado continuam limites reais, sem retorno falso.
4. Investigar a regressão medida de 3,15% na janela curta sem profiling.
   Cobertura continua 99,0864%/85,9795% nas janelas anteriores; no novo
   trecho de um milhão até o menu foi 96,1243%, com estado idêntico.
   A otimização antiga de polling permanece, mas o ganho histórico de
   7,17% não foi integralmente conservado no novo tempo medido. Não
   otimizar trocando semântica ou retirando síntese/verificações.

WAV real: `out/game-first/superbust-spu2-game9.wav`, 106.516 quadros a
48 kHz, 104.306 com sinal. Frames de Down/Up: `superbust-spu2-game9-vblank-768.bmp`
e `-778.bmp`. Proveniência e medidas locais em `spu2-final-evidence.json`.
O controle original da BIOS manteve a recusa do encoder 0x7E em EE
0x80007D20 / 17.690.079 instruções. Não ligar hipóteses nesse controle.
Detalhes em [FIRST-GAME-STATUS](FIRST-GAME-STATUS.md#spu2-audível-e-menu-original--05112026).
Nenhum ensaio deve permanecer ativo ao concluir a tarefa.

## Fronteira anterior — 04/11/2026 (histórico)

**Parado a pedido do mantenedor.** Não iniciar outro ensaio sem novo pedido.
Últimos ajustes concluídos: identidade numérica entre cópias e transporte
de proveniência por cache/writeback/refill. Quatro testes focados passaram;
sem avanço na fronteira real. CI final pendente; `cad88c0` passou no núcleo
e launcher nos seis alvos. Nenhum ensaio ou observador deve ficar ativo.

Usar `out/game-first/superbust-final-safe.ps2ncp`: checkpoint completo
verificado em `0x80002ACC`, 7.759.586.676 instruções totais,
7.759.588.054 ciclos EE, 7.727.170.000 instruções do jogo. Carrega em
0,859 s na última verificação, apenas 2.060 instruções até o bloqueio.
Preservar o build compatível em `out/replay-build`, fontes fixadas em
`out/replay-source-78973bb` (`cad88c0` mais ajustes finais), com hashes em
`superbust-final-build-provenance.json`. A `main` continua recebendo outras
mudanças; revisar esquema e recompilar tudo junto antes de trocar runtime.
Não repetir desde o boot para diagnosticar essa recusa.

**126 concluído**, com hipótese genérica de carry escalar explícita,
somente após provar que o prefixo completo de 7,125 bilhões tem zero
origens numéricas incertas. Cenário separado `499f9eaf33cc3468a1fa1e189bde88cbfd152fb8405511be2c363fe93ce5b493`.
Log `superbust-menu-126.log`; entrada `superbust-pad126.txt` solta (`FFFF`).
Terminou na mesma recusa em 292,052 s; não demonstrou ganho. O 127,
estrito e com identidade corrigida, também reproduziu a recusa. A última
verificação limitada salvou o checkpoint final acima e encerrou.

O 125 voltou à mesma recusa, Cross por 35 campos sem mudança visual.
A escrita inicial foi isolada em `SW 0x1CD120` / 7.727.167.542 do jogo;
`superbust-before-unknown-xy.ps2ncp` para uma instrução antes, e
`superbust-coordinate-prefix7727.ps2ncp` para 172.060 antes do DMA.
O domínio conserva 32 coordenadas Y distintas; não escolher bits zero.
Se necessário, esses estados reproduzem o caso sem a execução longa.

Checkpoints anteriores às novas flags escalares têm migração explícita,
com opt-in de runtime e SHA-256 dos campos antigos revalidado. Experimento
escalar desativado; ativação tardia recusada. Sete testes focados passaram.
O 123 executou de seis bilhões até 6,325 bilhões e salvou seu estado;
125 retomou desse checkpoint e testou a prova estrita antes dos cálculos
gráficos. CI `78973bb` e `052ae60` aprovada nos seis alvos aplicáveis.

Recusa atual: DMA gráfico VIF1 lê XYZ2 incerto em payload REGLIST;
EE reportado `0x1CE460`, 7.727.172.060 do jogo, IOP ativo `0xB46C`
/ 969.948.764. Tag conhecida em `0xF70C00`, MADR `0xF70C20`;
`0xF70C28` tem máscara `0x00FF0000` na coordenada Y, outras coordenadas
também incertas. Não substituir pelos bits zero do hull ou ignorar o DMA.
Preservar proveniência por cache/writeback/DMA e provar os efeitos gráficos,
ou completar a precisão aritmética antes de consumir esses bits.

**122 concluído**, continuação de 7,4 bilhões com Start aplicado antes
da animação. Pressionado em 7.434.819.087 ciclos, solto em 7.587.315.837:
31 campos. Os 57 frames comparáveis com o 117 tiveram hashes idênticos;
retornou à mesma recusa, sem menu/resposta visual demonstrados.
Log `superbust-menu-122.log`, entrada `superbust-pad122.txt` solta (`FFFF`).
Nenhum ensaio ou observador ficou em execução. Ainda faltam menu,
Up/Down/Cross e partida. Para reconstruir certificados já descartados
antes do checkpoint de fronteira, há também `superbust-menu117-latest.ps2ncp`
em 7,725 bilhões, anterior aos flushes do pacote atual.
Dados completos em [FIRST-GAME-STATUS](FIRST-GAME-STATUS.md).
Revisão de código `9113b7a`: sete testes focados e BIOS original passaram;
CI do núcleo e launcher aprovada nos seis alvos. Último registro documental
não altera código nem exige repetir essa matriz.

## Histórico imediato

Pedido ativo: continuar do aviso de Memory Card até o menu principal e
comprovar resposta visual aos controles e iniciar partida. **110 terminou**
em `0x1CE45C` / 7.284.393.384 por precisão DDA de UV triangular no GS.
IOP ativo `0xAE98` / 914.601.294. Superou as recusas VU do 108/109,
mas só aviso, créditos e Acclaim foram observados; scanout final preto.

**111 concluído; 112 retomado por checkpoint**, novas ferramentas locais e núcleo em
`out/dev-tools-build`. Núcleo, cabeçalhos, AOT e auxiliares recompilados
juntos, com hashes registrados em `superbust-menu111-build-provenance.json`.
Log `out/game-first/superbust-menu-111.log`; entrada `superbust-pad111.txt`,
captura `superbust-capture111.txt`. `ps2n-debug` confirmou a recusa anterior,
`ps2n-analyze` analisou o ELF, e o novo `DiagnosticRecorder` registra um
anel de 512 eventos após 7,28 bilhões em `superbust-menu111-diagnostic`.
Hipótese **explícita** UV triangular racional em 10.4; a precisão física
não está comprovada e o modo de referência mantém a recusa. Seis testes
focados e BIOS original passaram. Continuar até menu/navegação, corrigindo
cada nova recusa e registrando o PC. Não afirmar sucesso com replay,
limpeza de framebuffer ou hashes alternados do mesmo Acclaim. Manter as
hipóteses experimentais do diagnóstico explícitas e o modo BIOS original.
Evidências e identidades em [FIRST-GAME-STATUS](FIRST-GAME-STATUS.md).

Entrada local ativa baixa: `FFFF` solto, `BFFF` Cross, `FFF7` Start,
`FFBF` Down, `FFEF` Up. `10003` reproduz Cross 60 campos, solto 30,
depois Start 30 ligado/90 solto. Cancelar com `FFFF` após a abertura e
aplicar entradas manuais no menu. `10000` para no próximo VBLANK conhecido
em idle verificado. Capturas locais, nenhuma escrita host em RAM convidada.
Diagnóstico limitado a 90 minutos/16 bilhões e sempre supervisionado.
Captura econômica por padrão; habilitar todos os campos perto da fronteira
7,18 bilhões. Não consumir as 256 capturas com Acclaim alternado.
Checkpoint completo disponível: `out/game-first/superbust-live-7200.ps2ncp`
preserva 7,2 bilhões do jogo (7.232.416.676 totais), PC `0x1D2F0C`.
Carregamento real em 0,857 s, duas continuações de 1.000 instruções com
mesmo estado completo. **Não repetir o prefixo desde o boot.** Restaurar
com os mesmos BIOS/ROM1, hardware, NVM e disco verificados; recompilar
núcleo/AOT/harness juntos e autorizar explicitamente alteração de runtime
quando a correção preservar o esquema. O 111 acabou em CVT.W.S
`0x186DFC` / 7.323.722.395 do jogo, IOP ativo `0x47A40`.
O backing de RAM antigo continua insuficiente para retomada.
O 112 superou CVT por prova de resultado inteiro único e encontrou DIV.S
`0x186E60` / 7.323.722.420, IOP ativo `0x47888` / 919.517.436.
Usar `superbust-menu112-latest.ps2ncp` (7,3 bilhões do jogo), não o estado
parcial após a recusa. Faltam cerca de 23,7 milhões até a fronteira atual.
Diagnóstico em `superbust-menu112-diagnostic`; entrada manual
`superbust-pad112.txt`. A retomada anterior levou 60,72 s até a nova recusa.

## Última verificação curta — Simpsons, 05/11/2026

ReadRTC superado com UTC externo explícito. Janela de 120 milhões de
instruções, sem imagem; nova recusa IOP `0x267DC` / 17.733.070 em CDVD
HOWTO `0x1F402006`, fora do modo ocioso 2048/`0x80` suportado.
Ensaio encerrado, sem checkpoint novo. Não altera a tarefa ativa de
Super Bust-A-Move. Evidência no relatório do primeiro jogo.

## Checkpoint preservado — Simpsons

Continuação de The Simpsons: Hit & Run (SLUS-20624), ensaio 5: EE
`0x80005F00` / 93.117.072, IOP `0x25E34` / 15.691.717, SCMD 08 ReadRTC
não modelado. Investigar fonte/estado do RTC, formato BCD e transporte
da resposta antes de implementar; não inventar relógio ou sucesso.
MUL.S inicial, leitura de dados em DVD e descarte de FIFO vazia passaram.
576/448 bytes SIF1/SIF0, zero pacotes GIF/pixels/frames. Quatro testes
focados e regressão BIOS original passaram. Manter hipóteses do harness
explícitas; consultar PS2Recomp antes de implementar subsistemas.
Logs `out/game-first/simpsons-trial-{2,3,4,5}.log`; relatório
[primeiro jogo](FIRST-GAME-STATUS.md#reensaio-de-simpsons--04112026).

## Ferramentas disponíveis para a investigação corrente

Usar `ps2n-dev init/run/replay` para perfis locais novos, e `ps2n-debug log`
para resumir os logs existentes sem repetir a execução. O build gerenciado
é exclusivo por perfil; preservar os builds/processos ativos do jogo.
Comandos anteriores em [DEV-TOOLS](DEV-TOOLS.md); o limite de checkpoint
daquele relatório foi superado por `ps2n-checkpoint inspect`, pela API
`save_checkpoint/load_checkpoint` e pelos runners com `--resume=FILE`,
`--checkpoint-out=FILE`, `--checkpoint-every=N` e
`--checkpoint-scenario=SHA256`. Captura de processo legado Windows x64
requer `ps2n-capture` e adaptador de salvamento com ABI/imagem idênticas;
não aplicar adaptador de outra revisão. Evidência no relatório do jogo.

## Fechamento da residência GS

Concluir o job Linux x64 do launcher de `4fdd7dd` (núcleo já aprovado nos seis
alvos) e repetir cinco pares finais de
pequenas cargas/preenchimento, além da janela comercial com campos originais,
sem compilação ou emulação concorrente. A amostragem intermediária identificou
uma regressão CPU; o ajuste final passou nos testes, mas ainda precisa de
certificação de desempenho. Preservar os executáveis congelados e comparar
VRAM, máscaras, estado completo, PCM e entrada antes de anunciar ganho.
Não atribuir aceleração à GPU nas janelas em que todas as primitivas usam
fallback. Resultados por revisão em [GS-GPU-RESIDENCY](GS-GPU-RESIDENCY.md).
Os incrementos paralelos posteriores de cobertura exigem sua própria
comparação e não entram nas medições congeladas desta etapa.

## AOT — continuação independente da compatibilidade

`3c3a5b5` integra partições estáveis de 64 KiB com reuso por hash no
gerador/CMake/`ps2n-dev`. Cinco rodadas controladas: +19,24% de throughput
em 30 milhões sobre a referência anterior ao fetch/eventos; +5,39% sobre
a TU única já otimizada. Estado completo, RGBA/PCM e ciclos idênticos,
inclusive retomada de 10 + 20 milhões. Evidência e custos de build no
relatório estrutural abaixo. Próximo gargalo a medir: tradução/cache de
dados e as fronteiras explícitas do interpretador, que ainda executa
14,020133% dessa janela. Não deduzir os custos posteriores dos tempos
instrumentados anteriores à otimização.

Os dois primeiros incrementos estruturais estão medidos em
[AOT-STRUCTURAL-PERFORMANCE](AOT-STRUCTURAL-PERFORMANCE.md): fetch
especializado e eventos VU/VIF/DMA, +17,62% de throughput na janela longa
pareada. O pacote anterior continua em
[AOT-PERFORMANCE-STATUS](AOT-PERFORMANCE-STATUS.md).
Preservar o trabalho ativo do jogo e os checkpoints originais. Antes de
outra otimização, recolher o perfil após essas mudanças; o perfil anterior
não autoriza atribuir custos iguais ao novo caminho. Priorizar apenas
candidatas com ganho isolado, estado completo/RGBA/PCM equivalentes e
custo de código/build registrado. A descoberta automática das raízes
explícitas continua pendente; o particionamento já foi integrado.
Invalidação por páginas exige primeiro cobrir e testar todas as escritas,
DMA, cache/writeback e restauração. Não retirar polling, verificações ou
efeitos para aproximar tempo real; repetir a janela comercial pareada.

## Continuação independente — VU1 AOT, 05/11/2026

A primeira versão funcional está em `d6f0bd3`: geração offline pelo AOT
existente, seleção por identidade, invalidação, fallback explícito e
fixture própria com geometria GS, IRQ e checkpoints equivalentes. A tarefa
interativa do jogo acima permanece preservada; nenhum ensaio foi deixado ativo.

O próximo trabalho VU1 exige uma captura válida de invocação comercial:
observar MPG e raízes de início com `--vu1-capture=out/<perfil>/vu1`, gerar
`ps2n-aot --vu1` com todas as entradas observadas, compilar pelo manifesto
existente e repetir a mesma janela com `--vu1-interpreter`. Conferir estado
completo, ciclos/IRQ, RGBA e PCM; registrar tempo por campo e custo de build.
O checkpoint atual de Super Bust-A-Move tem apenas sentinelas VU1 e zero
instruções dessa unidade em 30 milhões EE; não executar esse conteúdo
artificialmente para anunciar validação comercial.

Priorizar a regressão do cenário integrado curto antes de ampliar cobertura:
a fixture isolada ganhou 17,40%, mas a integração curta consumiu 15,28% mais
tempo. P/EFU, controles I/M/D/T e prova de alvos indiretos ainda faltam;
não remover recusas ou pipelines. Mudanças na imagem integral recompilam
suas partições; reuso parcial entre imagens distintas ainda não existe.
Evidência e limites em [VU1-AOT-STATUS](VU1-AOT-STATUS.md).
