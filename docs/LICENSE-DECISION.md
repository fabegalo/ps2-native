# Decisão de licença — 2026-11-03

## Alpha nativa — distribuição em seis plataformas

O SDK pré-compilado continua contendo a obra combinada GPL-3.0. `sources.zip` inclui o projeto, as árvores verificadas e os patches; `sources/` acompanha as fontes das dependências binárias fixadas em `windows_alpha_tools` de `deps.lock.json`. Os textos originais de licença e avisos acompanham `licenses/` e essas fontes. Qt 6.12.1 permanece ligado dinamicamente, permitindo substituir suas bibliotecas. Os quatro módulos de origem (qtbase, qtdeclarative, qtsvg, qtimageformats) e, no Linux, ICU 73.2 acompanham os pacotes com suas fontes e avisos. O runtime e os executáveis preparados podem ser reconstruídos pelas interfaces CMake existentes. Python embutido, CMake, Ninja, FFmpeg e suas dependências preservam seus termos próprios; os DLLs MSVC são os redistribuíveis app-local da instalação usada no build. O LLVM (Apache-2.0 WITH LLVM-exception) não é redistribuído: o launcher baixa o arquivo oficial fixado na máquina do usuário; os jogos preparados não incluem runtime do LLVM. Os seis pacotes seguem essas obrigações e não contêm firmware, jogos, traduções proprietárias, saves ou dados do usuário.

## PS2Recomp como camada de execução — 10/11/2026

Cada `ps2n-game-<id>` liga o `ps2_runtime`/`ps2xIOP` do PS2Recomp (GPL-3.0)
com patches reproduzíveis verificados em `deps.lock.json` e é uma obra combinada sob a GPL-3.0; o código gerado é
local ao usuário e nunca é publicado. `ps2n`, a biblioteca de conteúdo e o
launcher não ligam o runtime. O mantenedor reautorizou patches locais no modelo ReXGlue em 10/11/2026; o patch de LTCG preserva os termos e créditos do PS2Recomp.

O patch `0016-preserve-dispatcher-resume.patch` adapta o rastreamento de transferências do [runtime de Waffle565/God-Of-War-Native-Port](https://github.com/Waffle565/God-Of-War-Native-Port/blob/runtime/ps2xRuntime/src/lib/ps2_runtime.cpp), sob GPL-3.0, preservando os créditos de Waffle565 e contribuidores. Corrige continuações no dispatcher compartilhado; não incorpora overrides nem traduções proprietárias de jogos.

O patch `0019-iop-original-disc-lookup.patch` adapta a busca ISO do patch 0003 de [KillzoneRecomp](https://github.com/drakolordx7/KillzoneRecomp/tree/master/patches/ps2recomp), Copyright (c) 2026 drakolordx7, sob MIT. O aviso integral está no patch e os limites de registros foram reforçados. O patch 0020 usa o patch 0005 como referência comportamental para reorganizar o wrapping IMAGE já existente no SDK.

O patch `0078-recompiler-register-locals.patch` adapta a geração de código com registradores em variáveis locais do patch 08 de [gow-native-pc](https://github.com/Vnnc1/gow-native-pc) (GPL-3.0), por sua vez derivado do patch 0017 de [KillzoneRecomp](https://github.com/drakolordx7/KillzoneRecomp/tree/master/patches/ps2recomp), Copyright (c) 2026 drakolordx7, sob MIT. O aviso integral está no patch; o checkpoint de laço foi ajustado a este runtime.

**Integração revisada em 13/11/2026:** somente SPU2 usa PCSX2 `646df006a4688063e56c0826e7ea4b8bb0c112c4` e o componente `ext/kzspu2` de KillzoneRecomp `a81c3309c846e12e54883295a871a95fc020b6fe`, sob GPL-3.0-or-later, preservando os avisos dos autores. Fontes e licenças permanecem nas árvores verificadas por `scripts/fetch-pcsx2-components.py`; revisões e hashes estão em `deps.lock.json`. A integração mantém a obra combinada sob GPL-3.0 e suas obrigações de código correspondente e avisos. O experimento GS foi retirado após falhas de dispositivo, conforme orientação do mantenedor. GS/IPU/VU desse port não integram o executável atual. Não houve distribuição.

O dispositivo gráfico opcional aprovado usa paraLLEl-GS `cc6184af7e0c03da603045ca371ffa5dae9b0655` (LGPL-3.0-or-later) e Granite `16e7395f6a4858c1783dbf6f521f90b9d5f82ac5` (MIT). Volk (MIT), Vulkan-Headers (Apache-2.0/MIT) e RapidJSON (MIT, com avisos próprios das dependências incluídas) têm revisões e árvores verificadas separadamente em `graphics_devices` de `deps.lock.json`. Os textos integrais e créditos permanecem nas fontes fixadas; eventual distribuição deve incluí-los e cumprir as obrigações de código correspondente da obra combinada GPL-3.0. O teste Vulkan local não constitui distribuição nem integração concluída ao jogo.

**30/11/2026 — microVU (removido em 13/12/2026, nada dele é mais compilado):** a integração aprovada também compila o microVU e o emissor x86 diretamente da mesma árvore PCSX2 verificada acima, sob GPL-3.0-or-later. Os avisos e créditos permanecem nas fontes originais; a ligação em `src/host/pcsx2_microvu.cpp` segue esses termos. A obra combinada continua sob GPL-3.0, com as mesmas obrigações de fontes correspondentes e avisos. Não houve distribuição.

**06/12/2026 — CDVD:** o layout de identificação de `sceCdReadKey` no patch `0217` adapta `pcsx2/CDVD/CDVD.cpp::cdvdReadKey` da mesma árvore verificada, Copyright 2002–2026 PCSX2 Dev Team, GPL-3.0-or-later. O HLE aprovado deriva a identificação de `SYSTEM.CNF` e do executável presentes na imagem; não incorpora o caso especial por título da referência.
O patch `0219` consulta os registradores, a transferência DMA3 e os estados de leitura dessa mesma referência e adapta seu cálculo de tempo de transferência, com os mesmos créditos e licença.
O quadro DVD do patch `0225` implementa os campos ID/IED/CPR_MAI/EDC descritos na [ECMA-267, segunda edição, seção 16](https://www.ecma-international.org/wp-content/uploads/ECMA-267_2nd_edition_december_1999.pdf), com vetores de divisão polinomial independentes; não copia outra implementação.

**22/12/2026 — ponto flutuante:** o patch `0271` é implementação própria do multiplicador e do divisor do PS2. A estrutura foi descrita primeiro por TellowKrinkle em [PS2Float](https://github.com/TellowKrinkle/PS2Float), repositório sem licença: serviu só como referência de comportamento, sem cópia de código. Os vetores de `tests/data` são resultados medidos em console, com a origem no cabeçalho de cada arquivo (`ps2autotests`, ISC; TechBlackouTT, issue 197 do parallel-ps2).

## Incorporação HLE do PS2Recomp — decisão de 07/11/2026

O mantenedor autorizou incorporar o código e validou a adaptação do kernel HLE
ao estado único do ps2-native, incluindo os termos GPL da distribuição combinada.
A migração aprovada em 08/11/2026 compila HLE e escalonador diretamente do
SDK fixado, com patches reproduzíveis de interfaces em `patches/ps2recomp`.
O kernel derivado local foi removido. Interfaces de contexto, memória e
hardware permanecem em `src/sdk_hle.cpp`, `src/sdk/` e no backend integrado.
Licença integral e origem estão em `licenses/PS2Recomp/{LICENSE,NOTICE}`;
créditos e licenças de DirectXTK e ps2-web-recomp estão em `licenses/`.
Também são compilados do SDK o carregador IRX, o kernel IOP, CDVD, RPC e
imports do `ps2xIOP` (`cmake/PS2Runtime.cmake`); CPU, RAM e interpretador
independentes do IOP upstream não são ligados.

O patch `0016`, aprovado em 10/11/2026, adapta a semântica de `iop_cpu.cpp`
do SDK fixado para instruções constantes compiladas offline em
`native/iop_cpu.h`. A implementação derivada mantém GPL-3.0 e os créditos
PS2Recomp; os adaptadores de conhecimento/proveniência e bytes preservam BSD-3-Clause.
O executor e os auxiliares aritméticos locais são substituídos, sem ligar
o interpretador ou importar outro estado de CPU/memória.

O código original mantém seus avisos BSD-3-Clause. Os binários que ligam este
componente GPL devem ser distribuídos sob os termos GPL-3.0, com código-fonte
correspondente e avisos aplicáveis; não são uma distribuição exclusivamente BSD.
As decisões M0 abaixo são históricas e anteriores a esta incorporação.

Não foram importados outro runtime/memória/GPU, overrides por jogo ou stubs de
sucesso. A primeira adaptação cobre syscalls de threads, semáforos e eventos,
SetupThread, SetupHeap/EndOfHeap, GetMemorySize e FlushCache (adaptada ao cache
compartilhado, sem usar o stub de sucesso do upstream). Serviços ausentes são
recusados explicitamente.

## Correção MOVZ/MOVN reutilizada — 09/11/2026

O patch `0014` adapta o patch 06 de [Vnnc1/gow-native-pc](https://github.com/Vnnc1/gow-native-pc/tree/d28a63d3fd0f2a412ff9018b52d2a9a3cbdb18fd/engine/patches), sob GPL-3.0. O cabeçalho preserva a origem e os créditos ao port God of War II (cxldsakeb, DaniSBR1 e contribuidores; commit `ddcc548`). A incorporação segue os termos GPL já adotados para o SDK; não inclui código gerado de jogos, outro runtime ou overrides por título.

## Reutilização efetiva: leitor do IPU — 07/11/2026

A rotina `bits_at` de [ps2-web-recomp, revisão
e026b971324068773eed88bf502437de9e581b6b](https://github.com/snuri00/ps2-web-recomp/blob/e026b971324068773eed88bf502437de9e581b6b/runtime/src/ipu/ipu.cpp)
foi copiada e adaptada em `include/ps2native/ipu.hpp`: troca a fila global pela
fila da instância e acrescenta `const`. A extração MSB-first de até oito bytes
mantém o algoritmo original; o chamador local verifica a disponibilidade total
antes de publicar a tabela. Copyright Samir Nuri, MIT, preservado em
`licenses/ps2-web-recomp/LICENSE`. Não adiciona dependência externa.

O despacho, retenção da qword parcial, limites da FIFO, estado desconhecido,
IRQ, checkpoints e testes usam os contratos existentes do ps2-native. Não
foram importados o decoder MPEG completo, HLE, ordenação zigzag interna do
doador ou suposições de temporização. As tabelas locais mantêm ordem de entrada.

**Decisão para o M0 (histórica, superada pela incorporação GPL de 07–08/11/2026 acima):** BSD-3-Clause para código original independente (`LICENSE`). No M0, nenhum código de GPL foi copiado, ligado, distribuído ou incorporado. Nenhuma dependência C++ externa foi adicionada. A matriz CI usa `actions/checkout` fixado no SHA da versão v4.2.2.

| Projeto consultado | Arquivos oficiais verificados | Licença declarada | Uso no M0 |
|---|---|---|---|
| [PS2Recomp](https://github.com/ran-j/PS2Recomp) | `LICENSE`, `ps2xRecomp/src/lib/elf_parser.cpp`, `control_flow_analyzer.cpp`, `vu_translator.cpp` | GPL-3.0 | consulta arquitetural, sem integração |
| [PCSX2](https://github.com/PCSX2/pcsx2) | `pcsx2/Docs/License.txt`, `pcsx2/Interpreter.cpp`, `pcsx2/Memory.cpp` | GPL-3.0 ou posterior | referência comportamental, sem integração |
| [N64Recomp](https://github.com/N64Recomp/N64Recomp) | repositório/licença | MIT | referência de conceito, sem código |
| [Play!](https://github.com/jpd002/Play-) | `License.txt`, `README.md` | licença permissiva de 2 cláusulas | referência arquitetural, sem código |

**Launcher desktop (opcional):** usa o [Qt 6](https://www.qt.io/licensing/open-source-lgpl-obligations) — módulos Core, Gui, Qml, Quick, QuickControls2, Svg e o plugin de formatos de imagem — sob **LGPL-3.0, ligado dinamicamente**, de modo que o usuário pode substituir as bibliotecas Qt. Nenhum código Qt é copiado; nenhum módulo disponível apenas sob GPL (Qt Charts, Qt Graphs, Qt Quick 3D, Qt Virtual Keyboard e afins) é usado; o núcleo e as ferramentas de linha de comando continuam sem dependência do Qt (`PS2N_LAUNCHER=AUTO|ON|OFF`). Uma distribuição futura do launcher deverá cumprir as obrigações da LGPL (texto da licença, aviso, bibliotecas substituíveis, sem ligação estática não autorizada); hoje não há distribuição. Ícones e arte do launcher são originais; o banner é o de `docs/assets`. Detalhes técnicos: [LAUNCHER.md](LAUNCHER.md).

Código GPL incorporado/derivado/ligado ao programa pode impor requisitos GPL sobre o trabalho resultante e obrigações de publicação do código correspondente, incompatíveis com apresentá-lo puramente como BSD. Antes de qualquer integração, decidir explicitamente: adotar GPL quando necessário, obter autorização compatível, ou usar uma implementação original independente. Distribuição separada de executáveis possui nuances jurídicas e não é uma exceção universal ao copyleft; **não presumir compatibilidade**. Revisão jurídica externa é apropriada antes de distribuição comercial.

Todos os artefatos AOT derivados de jogos continuam sujeitos aos direitos sobre o código de entrada. Não distribuir jogos, imagens, ELF, BIOS, fontes, logos, boot animations, assets proprietários ou traduzir e publicar código do usuário sem permissão.

**Saída PCM experimental (05/11/2026):** o backend Windows usa APIs do
SDK do sistema (`waveOut`/Winmm e XInput), sem incorporar um sintetizador
externo. Nos outros hosts, Qt Multimedia é opcional e ligado dinamicamente
sob LGPL-3.0, conforme a [documentação do módulo](https://doc.qt.io/qt-6.8/qtmultimedia-index.html#licenses-and-attributions).
Somente `QAudioSink` recebe PCM produzido pelo SPU2 do projeto; não há
decodificação de mídia nem código de emuladores externos neste backend.
As mesmas obrigações de uma futura distribuição Qt continuam aplicáveis.

Fontes consultadas em 03/11/2026:
- https://github.com/ran-j/PS2Recomp/blob/main/LICENSE
- https://github.com/PCSX2/pcsx2/blob/master/pcsx2/Docs/License.txt
- https://github.com/N64Recomp/N64Recomp/blob/main/LICENSE
- https://github.com/jpd002/Play-/blob/master/License.txt

## Auditoria do fast track M3.0

Consulta em 03/11/2026. Nenhuma integração de fonte, patch, biblioteca ou executável externo foi feita.
As implementações Direct ELF, Count/Compare, SIF1, VIF1 e overlays são originais BSD-3-Clause.

| Referência | Evidência auditada | Decisão |
|---|---|---|
| [gow-native-pc](https://github.com/Vnnc1/gow-native-pc/blob/d28a63d3fd0f2a412ff9018b52d2a9a3cbdb18fd/CREDITS.md) | LICENSE/CREDITS GPL-3.0; `engine/runtime.toml` fixa runtime Tobiichi; `games/gow1/game.toml` lista mapa, overrides e geradores | Arquitetura de pipeline como referência; não incorporar launcher, patches, runtime ou overrides |
| [PS2Recomp](https://github.com/ran-j/PS2Recomp/blob/e5636981a1c9de368f6b71e819c3dc188dfedbf4/LICENSE) | GPL-3.0; README e `ps2xIOP/README.md` distinguem compilador, runtime, IRX e HLE | Referência de organização em 03/11; superada pela incorporação de 07–08/11/2026 |
| [Play!](https://github.com/jpd002/Play-/blob/1f27232772e484bfb79364b751b84f41f4c87481/License.txt) | Licença permissiva de duas cláusulas; interfaces DMAC/INTC/SIF/VIF/VU/GS e IopBios consultadas | Reutilização potencial exige manter aviso/disclaimer e auditar dependências por arquivo. Não houve incorporação: adaptação de componentes completos traria CMIPS, JIT/Framework e serviços HLE acoplados |
| [PCSX2](https://github.com/PCSX2/pcsx2/blob/master/pcsx2/Docs/License.txt) | GPL-3.0-or-later verificada novamente | Continua referência comportamental; nenhuma integração |

O payload R3000A próprio desta etapa não implementa o formato/linker IRX e não usa módulos de Sony.
O código `ps2sdk/iop/system/sifman/src/sifman.c` foi consultado como fonte adicional de pesquisa;
seu cabeçalho declara AFL-2.0 e referência a SDK SCE. Nenhum trecho foi incorporado ou usado como
base de implementação; esta consulta não é aprovação de reutilização de seus arquivos.
