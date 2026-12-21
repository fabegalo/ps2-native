# Launcher desktop — arquitetura, contratos e validação

## Alpha nativa — seis plataformas

O workflow `release.yml` é a entrada de CI em push/PR e manualmente: reutiliza `launcher.yml` para compilar, executar os testes de conteúdo/runtime/UI e preparar Windows x64/ARM64, Linux x64/ARM64 e macOS Intel/Apple Silicon. Core e launcher continuam disponíveis separadamente para execuções manuais. Cada runner usa um único build Release/Ninja com paraLLEl-GS; os pacotes incluem o mesmo runtime pré-compilado e o mesmo fluxo AOT. Main/PR/manual geram somente candidatos. A versão vem só do arquivo `VERSION`; uma tag explícita `v<VERSION>`, em um commit da main, habilita a publicação após os seis pacotes passarem. O título é `ps2-native v<versão> — Alpha Release` (canal pela versão) e as notas vêm de `docs/releases/<versão>.md` e `.pt-BR.md`; arquivos e SHA-256 são conferidos novamente após download e upload para um rascunho antes de publicar a pré-release. Somente os seis pacotes são publicados como assets; os arquivos `.sha256` ficam internos ao CI. O workflow não cria tags; a criação da tag é a operação explícita de lançamento.

Windows usa ZIP, MSVC/Windows SDK instalados e ferramentas CMake/Ninja/Python nativas incluídas. ARM64 usa ferramentas ARM64; os utilitários x64 do SDK Qt são usados apenas durante a preparação. Linux usa TAR.GZ, Ubuntu 24.04 como ambiente de build e Qt 6.4 do sistema. macOS usa ZIP com `ps2-native.app`, Qt 6.12.1 universal incorporado e assinatura ad-hoc, sem notarização. macOS 15 é o ambiente de build. Pacotes não certificam execução de BIOS/jogos nessas plataformas.

A partir da alpha.2, pacotes Windows verificam a versão MSVC exigida pelo SDK e headers/bibliotecas Windows da arquitetura nativa antes de preparar BIOS ou jogo. O launcher oferece **Configurar e continuar**: após consentimento, baixa o bootstrapper oficial Visual Studio Build Tools 2026, verifica assinatura Microsoft e produto, e abre o instalador com MSVC/Windows SDK selecionados. O instalador mantém a confirmação de administrador/licença e eventual reinicialização. Cancelamento ou falha não iniciam a sessão; sucesso exige nova detecção antes de retomar a ação original. O fluxo usa o mesmo SDK/runtime/supervisor. Os pacotes Windows (x64 e ARM64) também exigem o LLVM oficial fixado que o SDK nomeia, o mesmo compilador do x360-native: com o mesmo consentimento, `setup-llvm.ps1` baixa o arquivo com retomada, verifica o SHA-256 antes de extrair, extrai só clang, clang++, lld-link, llvm-ar, llvm-rc, llvm-mt e os headers do Clang (cerca de 340 MB) para `toolchains/llvm-<versão>-<arquitetura>` dos dados do ps2n por pasta temporária renomeada, e remove o download. Os jogos compilam em `native/build-clang-<versão>`; executáveis preparados antes em `native/build` continuam sendo usados até nova preparação. `ps2n --check-setup` continua somente leitura, retornando 2 se faltarem componentes e 1 em falhas. A instalação completa em Windows limpo ainda não foi validada.

Linux/macOS precisam de CMake 3.24+, Ninja, Python 3.11+, pkg-config e bibliotecas de desenvolvimento FFmpeg com os majors registrados no SDK. No Linux, o `ps2n` instala uma vez o LLVM fixado do SDK (`cmake/InstallLLVM.cmake`, verificado por SHA-256) em `toolchains/` e compila os jogos em `native/build-clang-<versão>`, com a libstdc++ do sistema (pacote de desenvolvimento do C++); no macOS, o Apple clang das Command Line Tools. Ubuntu: as dependências são as mesmas do passo Linux em `launcher.yml`, incluindo GL/X11/ALSA, Qt/QML e FFmpeg. macOS: instalar Command Line Tools e `brew install cmake ninja python pkgconf ffmpeg`; o renderer Fidelity também requer loader/driver Vulkan (MoltenVK no macOS). Não há tradução de firmware nem jogos nos pacotes.

Para preparar um pacote, solicite o codemodel criando `out/build/.cmake/api/v1/query/codemodel-v2`, configure Release/Ninja, Qt, `PS2N_PARALLEL_GS=ON`, compile `ps2n-release-checks` e execute `python scripts/package-desktop.py --build out/build --platform <os-arch> --output <pasta-nova> --archive <arquivo.zip|arquivo.tar.gz>`. O probe sem conteúdo fornece o contrato de headers/defines/bibliotecas; o SDK reutiliza as funções EE/IOP/VU existentes. Fontes, avisos e manifestos acompanham o pacote. `verify-package.py` verifica arquivos, arquitetura e links confinados; o manifesto não é assinatura digital.

Os resultados e limites da candidata atual estão registrados em [NEXT-TASK](NEXT-TASK.md#atual--alpha-nativa-e-ci-de-release-em-seis-plataformas-07122026).

## Histórico anterior à integração atual


A política atual é AOT + HLE nativo: a BIOS/interface original e os jogos são alvos obrigatórios. HLE pode fornecer serviços de sistema, mas não telas substitutas. Interpretadores ficam somente em binários de validação. O comportamento de diagnóstico descrito abaixo é histórico e não autoriza fallback no produto. Ver [AGENTS.md](../AGENTS.md) e [arquitetura](ARCHITECTURE.md).

O executável `ps2-native` é o launcher desktop de desenvolvimento: organiza os dumps de BIOS, a NVM do console e as imagens de disco **do próprio usuário** e executa o diagnóstico de boot existente (`ps2n-boot`). Ele **não substitui** o Browser, a System Configuration nem o boot de disco do firmware: essas telas pertencem ao sistema original e só aparecerão quando o runtime puder executá-lo. Nenhuma tela do sistema é simulada; ações indisponíveis aparecem bloqueadas com o motivo.

## Camadas

| Camada | Local | Dependência | Papel |
|---|---|---|---|
| `ps2n_frontend` | `include/ps2native/frontend/`, `src/frontend/` | só `ps2n_core` | identificação, biblioteca persistente, contratos do runtime; testada em todos os hosts (`launcher-core`) |
| Launcher Qt | `launcher/` | Qt 6 (opcional) | janela QML, modelos, processos, automação |
| I/O comum | `src/io.cpp` | — | `write_file_atomically`, `InputFile` (leitura por faixa, 64 bits), `display_path`, `regular_file_size`; Unicode e caminhos longos do Windows |

A camada `ps2n_frontend` não tem dependência de GUI. Todo parser é do núcleo: ROM0 por `load_bios_rom0` (ROMVER, ROMDIR, EXTINFO, SHA-256), NVM por `load_nvm_image` contra o `ConsoleHardware` escolhido, perfis por `known_console_hardware`/`find_console_hardware`. Não há segundo parser de BIOS ou NVM no launcher.

### Identificação

- **BIOS:** arquivo de 4 MiB validado pelo núcleo; versão, região, tipo (console/devel/test), data, arquivos do ROMDIR e perfis de console compatíveis **pela ROMVER**. Sem perfil na base, o diagnóstico roda sem perfil e as leituras de registradores de placa/NVM são recusadas — nunca inventadas.
- **NVM:** anexada a uma BIOS e validada contra o perfil selecionado; um perfil de outra ROMVER é recusado.
- **Discos:** ISO 9660 com setores de 2048 bytes ou brutos de 2352 (Mode 1 e Mode 2 Form 1); descritor primário, `SYSTEM.CNF` (`BOOT2` → PlayStation 2, `BOOT` → PlayStation), serial, região, `VMODE`, mídia, aviso de truncamento. Leitura por faixa: imagens acima de 4 GiB são lidas sem carregar o arquivo. **CUE:** a folha é um disco, identificado pela primeira faixa de dados; as faixas que ela referencia não viram entradas próprias. CSO/ZSO/CHD/gzip são reconhecidos e recusados explicitamente (formato não suportado).
- **Capas:** apenas imagens do usuário (`<serial>.png/.jpg/.jpeg/.webp` numa pasta escolhida, ou imagem ao lado do disco). Nada é baixado.

### Compatibilidade

`Compatibility` é derivada da identificação: `pending`, `missing`, `invalid-image`, `unsupported-format`, `not-ps2`, `runtime-unavailable`. Os estados `boots`, `menus`, `in-game` e `playable` estão **reservados** para evidência futura do runtime e nunca são atribuídos hoje. `needs_attention()` marca apenas problemas do arquivo (ausente, ilegível, comprimido); um disco de PlayStation identificado não é um problema.

### Persistência

- `library.ps2nlib` e `settings.cfg` no diretório de dados (`--data-dir`, `PS2N_DATA_DIR` ou `AppDataLocation` do Qt). Formato texto versionado (`ps2-native library 1`), blocos `[entry]…[end]`, valores escapados, caminhos em UTF-8.
- Escrita atômica (arquivo temporário + rename) por um único worker. Arquivo de versão maior ou corrompido deixa a biblioteca **somente leitura**; ele nunca é sobrescrito.
- Entradas referenciam arquivos no lugar: ISOs, firmware e NVM **nunca são copiados**. A identidade de uma entrada é o SHA-256 do caminho normalizado (sem distinção de maiúsculas no Windows); `FileStamp` (tamanho, mtime) decide quando identificar de novo.

### Diagnóstico de boot

`DiagnosticRequest` → argumentos de `ps2n-boot` (`--expect-sha256`, `--console`, `--nvm`, `--max-instructions`, `--trace=events|full`), executado por `QProcess` sem bloquear a janela, com cancelamento, saída limitada a 100 mil linhas e gravação do log. `parse_diagnostic_line` (núcleo) lê `# result`, `# block point`, SIO da BIOS, `# romver`, `# console`, `# engine` e `# IOP:`. `ps2n-boot` é procurado ao lado do executável (ou no bundle macOS) e pode ser apontado nas configurações.

### Contratos futuros (não implementados)

`runtime.hpp` declara `Capability` (diagnóstico, Browser, boot de disco, controle, áudio, memory cards, GS fiel, renderizador Native), `RendererMode`, `SessionRequest`/`SessionState` e a interface abstrata `RuntimeSession`. Só o diagnóstico de boot está disponível; cada capacidade indisponível carrega o motivo exibido na interface. O launcher não deve ganhar caminhos alternativos para essas funções.

## Interface

Qt Quick/QML com estilo Basic personalizado (tema escuro preto/azul baseado no banner do projeto), páginas Início, Biblioteca, BIOS, Configurações e Sobre; barra lateral recolhível abaixo de 1120 px; detalhes da biblioteca acoplados em janelas largas e sobrepostos nas estreitas; arrastar e soltar arquivos ou pastas; atalhos `Ctrl+1…5` e `Ctrl+O`. Ícones são traços SVG originais renderizados por `QSvgRenderer`. Toda E/S de arquivos roda em `QThreadPool`; erros viram mensagens recuperáveis.

Automação para testes e validação visual: `ps2-native --automate --data-dir <dir> [--import <arquivo|pasta>]… [--expect-entries N] [--expect-valid N] [--run-diagnostic] [--screenshots <dir>] [--window-size LxA]`. Ela importa, espera a identificação, visita cada página, opcionalmente captura PNG e executa o diagnóstico, e confere a biblioteca gravada. No modo automação, avisos do QML fazem o teste falhar.

## Dependências e licenças

- **Qt 6.4 ou superior**, módulos Core, Gui, Qml, Quick, QuickControls2, Svg e o plugin de formatos de imagem (WebP do banner), todos sob **LGPL-3.0, com ligação dinâmica**. Módulos apenas GPL (Charts, Graphs, Quick 3D, Virtual Keyboard…) não são usados. Decisão registrada em [LICENSE-DECISION.md](LICENSE-DECISION.md).
- Sem exigência de AVX; nenhum código específico de CPU no launcher.
- `PS2N_LAUNCHER=AUTO` (padrão) compila o launcher só quando o Qt é encontrado; `ON` exige o Qt; `OFF` desativa. Builds headless e a CI do núcleo não dependem de Qt.

## Validação

- `launcher-core` (headless, roda na CI do núcleo nas seis plataformas): ISO, Mode 1/2 brutos, truncamento, sem `SYSTEM.CNF`, PlayStation, CSO, ruído, ausência, capas, CUE (dados + áudio, faixa ausente, só áudio, vazio), `SYSTEM.CNF` além de 4 GiB num arquivo esparso, BIOS/NVM pelo núcleo, persistência num caminho Unicode com mais de 300 unidades, configurações, busca em pastas, contratos e argumentos do diagnóstico.
- `launcher-ui-import` e `launcher-ui-restore` (plataforma offscreen, backend software): janela real, importação de ROM0 e ISO sintéticas, todas as páginas, diagnóstico com `ps2n-boot`, persistência e restauração pela segunda execução. Workflow [launcher.yml](../.github/workflows/launcher.yml): Windows x64/ARM64 (Qt 6.12.1 oficial), Linux x64/ARM64 (Qt 6.4 do Ubuntu 24.04), macOS Intel/Apple Silicon (Qt do Homebrew).
- Validação gráfica local (Windows 11 x64, plataforma `windows`, Qt 6.8.3): capturas de todas as páginas em 1360×860, 1600×1000 e 1000×660; importação de uma pasta local com 60 ROM0 reais (todas validadas pelo núcleo), uma ISO de DVD de PS2 e um CD de PlayStation em CUE/BIN multifaixa; diagnóstico numa ROM0 real até o limite de instruções, com a mensagem SIO da BIOS. Conteúdo do usuário referenciado no lugar, fora do Git.

## Limites

- Jogos, Browser, controle, áudio, memory cards e renderização não estão disponíveis: dependem do runtime. O botão Jogar fica bloqueado.
- Imagens comprimidas (CSO/ZSO/CHD/gzip), MDF/MDS e folhas CUE que referenciam subpastas não são lidas.
- Interface em inglês e português brasileiro; saída técnica do núcleo/diagnóstico permanece original. Sem pacote de distribuição; o launcher é ferramenta de desenvolvimento, sem release.
- A automação importa pelo mesmo caminho dos diálogos e do arrastar e soltar (`Launcher::importPaths`), mas **não** abre os diálogos de arquivo nem simula o mouse: diálogos nativos, arrastar e soltar real e leitores de tela não foram verificados. A janela real foi exercitada só no Windows; nos demais hosts a evidência é build + testes offscreen da CI.

## Ícone Windows e idiomas EN/PT-BR

- Ícone ICO original derivado de `assets/app-icon.svg` em sete tamanhos (16–256), embutido no executável Windows por recurso RC. O atalho local aponta também explicitamente para esse ICO.
- Configurações → Idioma: Automático, English e Português (Brasil). Automático acompanha o idioma do sistema; preferência `language=auto|en|pt-BR` no mesmo `settings.cfg`, tolerando configurações antigas e valores desconhecidos.
- Catálogo UTF-8 `launcher/i18n/pt_BR.json` embutido por Qt Resources, com 356 textos compartilhados por `QTranslator` (incluindo capacidades do runtime e avisos com plural); inglês é o texto-fonte. Troca imediata por `QQmlEngine::retranslate`, apenas quando o idioma muda. Firmware, nomes de arquivos e saída técnica do núcleo/diagnóstico permanecem originais.
- Página Início ajustada para manter os cartões de status e a seção de adicionados recentemente visíveis na janela padrão (1360×860), empilhar as ações do Hero em janelas estreitas (1000×660), preencher o estado sem BIOS ativa no cartão Sistema e evitar corte de rótulos nos contadores da Biblioteca (`StatTile`). Textos de capacidade refletem o estado atual do diagnóstico experimental (GS, SIO2, SPU2, Memory Cards e execução de discos), mantendo bloqueadas as ações sem runtime no launcher.
- Windows x64 Release/Qt 6.8.3: `launcher-core`, `launcher-ui-clean`, `launcher-ui-import` e `launcher-ui-restore` aprovados; automação verifica alternância PT-BR/EN, importação, diagnóstico e restauração. Persistência e recusa de idioma inválido testadas no núcleo. Placeholders do catálogo conferidos. Ícone extraído do PE por API Windows.
- CI desta alteração ainda não executada (commit local). CI anterior `701e6ac`: núcleo aprovado nos seis alvos; launcher aprovado nos dois Linux, com falhas preexistentes nos dois Windows e dois macOS. Não houve validação visual por Computer Use.

## Correção da CI do launcher

Causas comprovadas nos logs das execuções `41751116240` e `41758516457`:

- Windows x64/ARM64: o servidor Qt entrega `.sha1` como `application/octet-stream`. O cast PowerShell de `byte[]` para string produzia números decimais, gerando falso mismatch. O workflow agora grava e lê o checksum como texto, valida seus 40 dígitos hexadecimais e mantém a comparação com o arquivo baixado. O qtbase oficial também foi baixado e conferido localmente.
- Após destravar o checksum, a configuração Windows revelou um segundo problema: os arquivos Qt têm prefixo plano (`bin/`, `lib/`, `include/`), sem `6.8.3/msvc2022_64`. A extração agora usa destinos explícitos e separados para host x64 e alvo ARM64.
- macOS Intel/ARM64: `StandardKey.Open` representa várias combinações. A propriedade `sequences: [StandardKey.Open]` registra todas, eliminando o aviso que corretamente reprovava a automação. `CoverArt.palette` foi renomeada para `coverPalette` para não sombrear a propriedade introduzida no Qt recente. Os critérios de falha por avisos QML foram preservados.

Correções: `bfa70f2` e `67aed98`. A validação dos seis alvos do commit `67aed98` está na [execução do launcher](https://github.com/fabegalo/ps2-native/actions/runs/41758760249). Nenhum firmware ou jogo foi necessário para esses testes.

Resultado confirmado: **seis de seis jobs do launcher aprovados** em `67aed98` (Windows x64/ARM64, Linux x64/ARM64, macOS Intel/Apple Silicon), com build e testes de núcleo da interface, importação, diagnóstico e restauração. A [CI do núcleo](https://github.com/fabegalo/ps2-native/actions/runs/41758760050) também aprovou seus seis alvos no mesmo commit. Isso comprova os contratos sintéticos do launcher; não comprova Browser ou gameplay.
