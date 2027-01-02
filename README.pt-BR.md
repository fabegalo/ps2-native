# ps2-native

[English](README.md) · [Tutorial](https://fabegalo.github.io/native-projects/pt-br/tutorials/#ps2-native) · [Downloads](https://github.com/fabegalo/ps2-native/releases) · [Resultados](STATUS.md)

Inicie o Browser original do PlayStation 2 e execute jogos recompilados no PC a partir da sua BIOS e dos seus discos.

<p align="center">
  <img src="docs/assets/screens/browser.png" alt="Browser original com um Memory Card" width="49%" />
  <img src="docs/assets/screens/god-of-war-gameplay.png" alt="God of War no convés" width="49%" />
</p>

<p align="center">
  <img src="docs/assets/screens/shadow-of-the-colossus.png" alt="Shadow of the Colossus em execução" width="49%" />
  <img src="docs/assets/screens/super-bust-a-move.png" alt="Super Bust-A-Move em execução" width="49%" />
</p>

## Estado atual

Versão alfa experimental. O Browser original e um conjunto pequeno de jogos já rodaram no Windows x64. O modo Fidelidade requer Vulkan. A velocidade e a qualidade gráfica variam por cena.

## Primeiros passos

1. Extraia todo o pacote. Confira os [requisitos do sistema](docs/LAUNCHER.md) antes de iniciar.
2. Abra `ps2-native.exe` no Windows, `./ps2-native` no Linux ou `ps2-native.app` no macOS. Importe a BIOS e escolha o perfil correspondente ao seu console.
3. Inicie o console para testar o Browser ou importe um disco e selecione **Jogar**. A primeira preparação pode levar vários minutos e consumir vários GiB.

Abra **Configurações → RetroAchievements → Conta** para ativar conquistas casuais em discos compatíveis. Você pode jogar sem entrar na conta.

Use somente arquivos que você tem autorização para usar. O projeto não inclui jogos, firmware do console ou chaves.

<details>
<summary>Compilar a partir do código</summary>

## Compilar e testar

Para compilar com RetroAchievements, use [Native Achievements](https://github.com/fabegalo/native-achievements). O empacotamento para desktop usa as duas revisões de `deps.lock.json`.

Requisitos: **Python 3.12+** (baixa e verifica o CMake 4.5.2 e o CTest em uma pasta do projeto), **Ninja** e, no Windows, **Visual Studio Build Tools** (STL, CRT e Windows SDK do MSVC; o compilador é o LLVM fixado descrito abaixo). Não há exigência de instruções AVX.

```sh
git submodule update --init external/ps2recomp
pwsh scripts/apply-sdk-patches.ps1
python scripts/bootstrap_cmake.py cmake -S . -B out/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DPS2X_RELEASE_LTCG=OFF -DPS2N_PARALLEL_GS=ON
python scripts/bootstrap_cmake.py cmake --build out/build --parallel
python scripts/bootstrap_cmake.py ctest --test-dir out/build --output-on-failure
```

O ps2-native tem um único compilador, o mesmo do x360-native: no Windows (x64/ARM64) e no Linux (x64/ARM64), `clang`/`clang++` com `lld` do LLVM oficial 23.1.7 fixado, que o configure instala uma vez (verificado por SHA-256) em `out/dependencies/toolchains`; no macOS, o Apple clang do Xcode. No Windows, execute o CMake no ambiente de desenvolvedor do Visual Studio, que fornece a STL, o CRT e o Windows SDK do MSVC usados pelo compilador. MSVC `cl`, clang-cl, GCC e os geradores Visual Studio não são suportados; uma árvore configurada com eles precisa ser configurada de novo.

Para o launcher desktop, indique o Qt 6.12.1 em `CMAKE_PREFIX_PATH`, configure com `-DPS2N_LAUNCHER=ON` e compile `ps2-native`. As bibliotecas e os plugins Qt precisam estar disponíveis ao executável. Importe uma BIOS, escolha seu perfil em **BIOS → Console e NVM** e selecione **Abrir Browser do PS2** ou **Jogar** em um disco. Sem NVM anexada, perfis suportados usam NVM virtual persistente; um dump anexado ausente ou inválido é recusado. Launcher e CLI compartilham o armazenamento do console; `--data-dir` seleciona a biblioteca, as configurações e o cache de capas do launcher.

O GitHub Actions compila e testa **Windows x86-64/ARM64, Linux x86-64/ARM64 (incluindo a arquitetura do Steam Deck) e macOS Intel/Apple Silicon**. Compilar nos seis alvos não comprova que os jogos de PS2 funcionam neles.

O launcher busca as capas de PS2 que faltam pelo serial do disco no [xlenore/ps2-covers](https://github.com/xlenore/ps2-covers), sem chave de API. Imagens locais têm prioridade. As capas baixadas ficam em cache de até 64 MiB no diretório de dados do launcher e continuam disponíveis offline; capas ausentes mantêm a arte gerada. As imagens não são distribuídas com o projeto.

</details>

[Aplicativo](docs/LAUNCHER.md) · [Ferramentas](docs/DEV-TOOLS.md) · [Documentação](docs/README.md) · [Contribuir](CONTRIBUTING.md)

O código original conserva **[BSD-3-Clause](LICENSE)**. O [kernel HLE compilado diretamente do PS2Recomp](licenses/PS2Recomp/NOTICE) usa **[GPL-3.0](licenses/PS2Recomp/LICENSE)**; binários combinados devem cumprir a GPL-3.0, incluindo o código-fonte correspondente. O componente SPU2 do PCSX2 compilado nos jogos também é GPL-3.0; o microVU do PCSX2 foi removido em 13/12/2026, e o microcódigo VU roda pelo recompilador VU offline do próprio PS2Recomp. Firmware, jogos, NVM específica de aparelho e traduções proprietárias não estão incluídos. Veja as [decisões de licenciamento](docs/LICENSE-DECISION.md).
