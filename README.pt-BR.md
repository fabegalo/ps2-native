<div align="center">

<img src="docs/assets/ps2-native-banner.png" alt="ps2-native — banner de recompilação nativa do PlayStation 2" width="100%" />

# ps2-native

**Projeto aberto de pesquisa para executar software original do PlayStation 2 por recompilação nativa antecipada (AOT).**

[![CI](https://img.shields.io/github/actions/workflow/status/fabegalo/ps2-native/build.yml?branch=main&label=CI)](https://github.com/fabegalo/ps2-native/actions/workflows/build.yml)
[![Experimental](https://img.shields.io/badge/estado-experimental-orange)](STATUS.md)
[![Licença](https://img.shields.io/badge/licen%C3%A7a-BSD--3--Clause%20%2B%20GPL--3.0-blue)](docs/LICENSE-DECISION.md)

[English](README.md) · [Português (Brasil)](README.pt-BR.md) · [Estado atual](STATUS.md) · [Documentação](docs/README.md) · [Como contribuir](CONTRIBUTING.md)

</div>

> **Experimental, mas já roda jogos comerciais.** God of War, Shadow of the Colossus e Super Bust-A-Move iniciam a partir do disco do próprio usuário, são recompilados antecipadamente e rodam de forma nativa, com imagem, som e controle. A compatibilidade ainda é restrita e a velocidade varia por cena. A primeira versão é uma alpha experimental; CI aprovada não comprova jogabilidade em cada plataforma.

## Alpha nativa 0.1.0-alpha.2

[Baixe a alpha](https://github.com/fabegalo/ps2-native/releases/tag/v0.1.0-alpha.2). Escolha em Assets o arquivo para seu sistema e CPU.

O CI prepara `0.1.0-alpha.2` para Windows, Linux e macOS, em x64 e ARM64, com o mesmo launcher, ferramentas PS2Recomp e SDK do runtime pré-compilado. No Windows, CMake, Ninja e Python acompanham o pacote. Linux/macOS usam CMake, Ninja, Python 3, pkg-config, compilador C++20 e FFmpeg de desenvolvimento nativos; a ABI exigida está em `sdk/ps2n-sdk.json`. As dependências e formatos estão em [Launcher](docs/LAUNCHER.md). BIOS e discos devem ser seus e autorizados; não acompanham o pacote. O modo Fidelity exige GPU/driver Vulkan; a validação de hardware é Windows 11 x64 / RTX 4070.

Extraia a pasta completa. No Linux, use `./ps2n --check-setup` e `./ps2-native`; no macOS, use `ps2-native.app/Contents/MacOS/ps2n --check-setup` e abra o app. No Windows, abra `ps2-native.exe`. Importe BIOS/disco, selecione o perfil correspondente e use Jogar ou as ações do console. O primeiro preparo compila o software original e pode levar vários minutos e ocupar vários GiB. Confira os arquivos com `tools\python\python.exe verify-package.py .`.

Os pacotes Windows verificam os pré-requisitos pelo launcher. Se faltar algo, escolha **Configurar e continuar** para baixar o instalador oficial verificado da Microsoft com MSVC e Windows SDK selecionados e, nos pacotes x64, o compilador LLVM oficial fixado (verificado por SHA-256, compartilhado entre jogos, dispensável para jogar). A Microsoft cuida da autorização de administrador e dos termos; o preparo só continua após uma checagem bem-sucedida. A instalação completa em um Windows limpo ainda não foi validada.

A raiz padrão é `%LOCALAPPDATA%/ps2-native` no Windows, `$XDG_DATA_HOME/ps2-native` (ou `~/.local/share/ps2-native`) no Linux e `~/Library/Application Support/ps2-native` no macOS. `native/` contém o preparo; `console/` contém cartões/NVM. `PS2N_DATA_DIR` seleciona uma raiz de dados compartilhada explícita. `--data-dir` do launcher altera biblioteca/configurações, sem redirecionar o armazenamento do console. Nunca apague a pasta `console` para limpar cache de build.

A compatibilidade ainda é limitada. Killzone apresenta ruído forte no áudio, artefatos e baixo desempenho; está fora do conjunto validado para a alpha. Uma falha de formatação do Browser permanece sem causa confirmada, apesar de novas tentativas isoladas bem-sucedidas. Outras plataformas, todas as revisões de firmware, boot DVD9 pelo console, jogos completos e velocidade estável não estão certificados. Consulte [as evidências e limitações atuais](docs/NEXT-TASK.md). Os pacotes incluem fontes, avisos das dependências, manifesto de arquivos e verificador.

## O que é o ps2-native?

O objetivo é executar os **jogos e a BIOS/Browser originais do PlayStation 2** em computadores modernos, seguindo o modelo do x360-native: o código do jogo é traduzido estaticamente (**AOT**) para código nativo e o resto do console vem de um runtime compartilhado com serviços HLE nativos. Cada jogo passa pelo mesmo fluxo genérico (**Importar → Preparar → Jogar**), não por um port individual: quando um título novo falha, a correção vai para o componente compartilhado.

## O que já roda

<table>
<tr>
<td width="50%"><img src="docs/assets/screens/god-of-war-title.png" alt="Tela de título do God of War rodando nativamente" /></td>
<td width="50%"><img src="docs/assets/screens/god-of-war-intro.png" alt="Abertura do God of War rodando nativamente" /></td>
</tr>
<tr>
<td><b>God of War</b> (SCUS-97399): menu, abertura e a fase do navio jogáveis; perto de 60 VBlank/s na maior parte das cenas numa RTX 4070.</td>
<td>A abertura, renderizada pelo paraLLEl-GS.</td>
</tr>
<tr>
<td><img src="docs/assets/screens/shadow-of-the-colossus.png" alt="Gameplay do Shadow of the Colossus rodando nativamente" /></td>
<td><img src="docs/assets/screens/super-bust-a-move.png" alt="Gameplay do Super Bust-A-Move rodando nativamente" /></td>
</tr>
<tr>
<td><b>Shadow of the Colossus</b> (SCUS-97472): chega ao gameplay, inclusive com os módulos que o próprio jogo liga; as correções das macros do VU0 acabaram com os artefatos.</td>
<td><b>Super Bust-A-Move</b> (SLUS-20115): título, menus e partidas em velocidade total.</td>
</tr>
</table>

As imagens vêm dos executáveis nativos que o `ps2n` gera a partir dos discos do próprio usuário (Windows x64, modo Fidelity). Jogos, firmware e traduções geradas nunca são distribuídos.

## Estado atual

| Subsistema | Hoje | Ainda falta |
|---|---|---|
| **EE (R5900)** | Recompilação estática pelo [PS2Recomp](https://github.com/ran-j/PS2Recomp) com ~170 patches versionados; código que o jogo carrega ou religa é capturado e preparado como módulo nativo | Cobrir mais jogos; saída dos ps2autotests para ELF iniciado sem disco |
| **VU0 / VU1** | Modo macro do VU0 traduzido junto com o EE; microprogramas VU0/VU1 encontrados no executável e compilados offline pelo recompilador VU do próprio PS2Recomp, com o núcleo escalar próprio só para código ainda não preparado; VU1 em thread própria por padrão (`PS2N_VU1_THREAD=0` para diagnóstico síncrono) | Caminho nativo da VU1 no ARM64 |
| **Gráficos** | [paraLLEl-GS](https://github.com/Arntzen-Software/parallel-gs) em Vulkan (modos Fidelity e Enhanced), GS em thread própria, PATH1/2/3 e vídeo IPU | D3D12/Metal; ajuste de velocidade por cena |
| **IOP, som e dispositivos** | ps2xIOP com HLE e módulos originais do disco, SPU2 do PCSX2 a 48 kHz, CDVD/DVD-9, memory cards compartilhados, IPU | Mais serviços do IOP; certificar áudio e saves |
| **Controle** | DualShock 2 pelo SDL3 (botões, analógicos, pressão, vibração, conectar com o jogo aberto), teclado como reserva | Remapeamento no launcher |
| **BIOS / Browser** | OSDSYS original preparado e iniciado no mesmo runtime | Validar mais revisões de firmware e o ciclo sistema → jogo → sistema |

**O registro atualizado e baseado em evidências fica em [STATUS.md](STATUS.md)**; o trabalho ativo está na [próxima tarefa](docs/NEXT-TASK.md).

## Como funciona

1. `ps2n prepare` lê um disco obtido legalmente, confere a revisão da BIOS/NVM, extrai o ELF de boot e os módulos que conseguir achar e analisa o código alcançável.
2. O PS2Recomp traduz o código EE para C++20; os patches do projeto e a análise genérica cobrem delay slots, tabelas de salto, módulos relocáveis e instruções macro do VU0.
3. O código gerado vira um executável nativo por jogo, ligado ao runtime compartilhado (HLE de kernel/IOP, GS, VU1, SPU2, IPU, dispositivos).
4. Durante o jogo, código que o primeiro build não viu é reportado, vira ponto de entrada e é recompilado automaticamente. Nada é pulado em silêncio.

**Desempenho primeiro, sem perder fidelidade:** otimizar o gargalo medido sem remover efeitos nem mudar lógica, física ou temporização.

## Compilar e testar

Requisitos: **CMake 3.21+**, **compilador C++20** e **Ninja** (ou gerador nativo compatível). Não há SDK externo obrigatório nem exigência de instruções AVX.

```sh
git submodule update --init external/ps2recomp
pwsh scripts/apply-sdk-patches.ps1
cmake -S . -B out/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DPS2X_RELEASE_LTCG=OFF -DPS2N_PARALLEL_GS=ON
cmake --build out/build --parallel
ctest --test-dir out/build --output-on-failure
```

No Windows x64, uma árvore Ninja nova compila com clang-cl do LLVM oficial fixado, que o configure instala uma vez (verificado por SHA-256) em `out/dependencies/toolchains`; execute-o no ambiente de desenvolvedor MSVC, que continua fornecendo STL, CRT e Windows SDK. Acrescente `-DPS2N_COMPILER=msvc` para usar o MSVC; uma árvore existente mantém seu compilador. Também é possível usar o gerador Visual Studio do CMake (MSVC, ou `-T ClangCL`); em builds com várias configurações, usar `--config Release` para compilar e testar.

Para o launcher desktop, indique o Qt 6.4+ em `CMAKE_PREFIX_PATH`, configure com `-DPS2N_LAUNCHER=ON` e compile `ps2-native`. As bibliotecas e os plugins Qt precisam estar disponíveis ao executável. Importe uma BIOS, escolha seu perfil em **BIOS → Console e NVM** e selecione **Abrir Browser do PS2** ou **Jogar** em um disco. Sem NVM anexada, perfis suportados usam NVM virtual persistente; um dump anexado ausente ou inválido é recusado. Launcher e CLI compartilham o armazenamento do console; `--data-dir` seleciona a biblioteca, as configurações e o cache de capas do launcher.

O GitHub Actions compila e testa **Windows x86-64/ARM64, Linux x86-64/ARM64 (incluindo a arquitetura do Steam Deck) e macOS Intel/Apple Silicon**. Compilar nos seis alvos não comprova que os jogos de PS2 funcionam neles.

O launcher busca as capas de PS2 que faltam pelo serial do disco no [xlenore/ps2-covers](https://github.com/xlenore/ps2-covers), sem chave de API. Imagens locais têm prioridade. As capas baixadas ficam em cache de até 64 MiB no diretório de dados do launcher e continuam disponíveis offline; capas ausentes mantêm a arte gerada. As imagens não são distribuídas com o projeto.

### Ferramentas de desenvolvimento

A execução usa o submódulo fixado do [PS2Recomp](https://github.com/ran-j/PS2Recomp), com patches versionados autenticados por `deps.lock.json`. No Windows, `scripts/apply-sdk-patches.ps1` aplica os patches de forma idempotente (`-Check` verifica, `-Revert` restaura o pin). Release sem LTCG evita links muito demorados no MSVC para jogos grandes; as demais flags Release do upstream são preservadas.

```sh
# Extrair um disco obtido legalmente, recompilar com o PS2Recomp, compilar e executar.
./out/build/ps2n play seu-disco.cue
```

VIF1/VU1 e a saída do GS rodam em thread própria por padrão, sem precisar definir variável de ambiente. Use `PS2N_VU1_THREAD=0` somente para diagnóstico síncrono. `ps2n play` mantém cada jogo preparado em `out/build/games/<id>`. A preparação é toda offline e nunca executa o jogo: encontra rotinas EE e microprogramas VU por análise, inclusive bibliotecas de rotinas VU que o jogo copia para programas que monta sozinho. Uma entrada EE ausente encerra a sessão como lacuna reportada da preparação, em vez de ser aprendida; microcódigo VU não encontrado roda no núcleo VU próprio. `PS2N_VU_RECORD=1` grava `vu/programs.txt` só como diagnóstico. Módulos EE em formatos além de xff2 ainda são capturados em sessão, uma lacuna registrada em [NEXT-TASK](docs/NEXT-TASK.md). A primeira preparação leva vários minutos; a compatibilidade depende do PS2Recomp e do jogo.

Caminho experimental de firmware: `ps2n prepare-bios <ROM0> <perfil-do-console> <NVM|--virtual-nvm>` prepara o ELF OSDSYS original, validando revisão/perfil/NVM; `ps2n bios` com os mesmos argumentos também o inicia. Para payloads compactados suportados, a primeira execução captura e verifica a saída do loader original, prepara o módulo OSDSYS descompactado por hash e o relança automaticamente; as seguintes o reutilizam. O boot e a navegação do Browser precisam ser validados por revisão. Os originais permanecem somente para leitura.

No launcher, **Abrir Browser do PS2** inicia o console original sem disco. **Ligar console com disco** passa pelo firmware original e inicia o jogo selecionado; com o console aberto, ficam disponíveis **Inserir disco**, **Ejetar disco** e **RESET**. O RESET inicia o disco inserido ou retorna ao menu original quando vazio. **Jogar** mantém a execução direta. Fechar a janela do jogo encerra a sessão.

O equivalente na CLI é `ps2n console <ROM0> <perfil-do-console> <NVM|--virtual-nvm> --control <novo-arquivo-da-sessão> [--disc <imagem>] [--available-disc <imagem>]...`. Os discos disponíveis e os módulos de firmware são preparados antes da execução; esse modo informa lacunas AOT sem reiniciar a sessão. Use um caminho de controle novo a cada sessão. Os quadros DVD exigem geometria de camada única verificada; a geometria de camada dupla continua explicitamente não suportada.

Use o argumento explícito `--virtual-nvm` no lugar de um dump para criar uma EEPROM virtual persistente de um perfil de console suportado e verificado. Tanto a EEPROM importada quanto a virtual mantêm o estado gravável em `console/nvm`, separado por ROM, perfil de hardware e origem; as configurações nunca alteram o dump original. Um dump ausente ou inválido não seleciona o modo virtual automaticamente. O Browser original faz a configuração inicial quando necessário, e perfis não suportados continuam gerando erros explícitos. `ps2n use-bios` aceita o mesmo argumento para jogos.

Selecione o firmware do console para os jogos com `ps2n use-bios <ROM0> <perfil-do-console> <NVM>`; o launcher passa o BIOS/perfil/NVM selecionado ao preparo e ao Play. Os jogos compartilham os cartões em `console/mc0` e `console/mc1` dentro de `PS2N_DATA_DIR` (por padrão, ao lado do diretório de jogos da CLI); `PS2N_CONSOLE_STATE_ROOT` substitui esse local. Cada cartão usa uma imagem `.ps2n-card.raw` comum aos serviços de arquivos e ao SIO2. Pastas de saves existentes são importadas no primeiro uso e preservadas. Um cartão antigo por jogo com conteúdo exige migração explícita antes de trocar a raiz; ele nunca é mesclado ou excluído silenciosamente. A integração do SECRMAN original permanece experimental e ainda não comprova autenticação do cartão nem gameplay.

ROM0, ROM1/ROM2, NVM, jogos e traduções proprietárias geradas **não são fornecidos**. Mantenha esses arquivos localmente e não os publique no repositório. A correspondência BIOS/NVM deve ser validada, não presumida pelo nome.

## Roadmap

A direção é **AOT genérico de EE/IOP/VU + serviços HLE nativos → BIOS/Browser original e jogos, com GS/DMA/SPU2, controles e temporização fiéis → launcher multiplataforma e velocidade original medida**. BIOS e jogos são alvos obrigatórios; concluir o boot de hardware não é pré-requisito para avançar no caminho de um jogo. Isso não é uma promessa de compatibilidade nem um cronograma de lançamento. Acompanhe a [próxima tarefa de engenharia](docs/NEXT-TASK.md) para o trabalho ativo.

## Contribuição e documentação

Contribuições devem incluir testes focados e evidências, manter um núcleo único em C++20 para todas as plataformas e evitar hacks por jogo, fallbacks silenciosos e cópias desnecessárias. Consulte [CONTRIBUTING.md](CONTRIBUTING.md), [arquitetura](docs/ARCHITECTURE.md), [documentação técnica](docs/README.md) e [status](STATUS.md).

## Licença

O código original conserva **[BSD-3-Clause](LICENSE)**. O [kernel HLE compilado diretamente do PS2Recomp](licenses/PS2Recomp/NOTICE) usa **[GPL-3.0](licenses/PS2Recomp/LICENSE)**; binários combinados devem cumprir a GPL-3.0, incluindo o código-fonte correspondente. O componente SPU2 do PCSX2 compilado nos jogos também é GPL-3.0; o microVU do PCSX2 foi removido em 13/12/2026, e o microcódigo VU roda pelo recompilador VU offline do próprio PS2Recomp. Firmware, jogos, NVM específica de aparelho e traduções proprietárias não estão incluídos. Veja as [decisões de licenciamento](docs/LICENSE-DECISION.md).
