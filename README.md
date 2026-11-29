# Best Linux Editor

Editor de texto simples para Linux Mint 22.3 Cinnamon. As abas abertas e suas alterações reaparecem quando você abre o editor de novo, inclusive após reiniciar. Use **Salvar** ou **Salvar como** para gravar em um arquivo.

## Instalação

Baixe o pacote `.deb` em [Releases](https://github.com/raivitor/best-linux-editor/releases/latest). Execute o comando abaixo na pasta do arquivo, substituindo `X.Y.Z` pela versão baixada.

```sh
sudo apt install ./best-linux-editor_X.Y.Z_amd64.deb
```

Abra **Best Linux Editor** pelo menu do Cinnamon ou execute `ble` no terminal. Para abrir um arquivo, use `ble caminho.txt`. O comando `best-linux-editor` também funciona.

## Compilação

```sh
sudo apt install build-essential pkg-config libgtk-4-dev libsqlite3-dev desktop-file-utils
make check check-package
```

Para testar os cliques e o salvamento das abas em uma tela virtual, instale `xvfb`, `xauth` e `xdotool` e execute `make check-ui`.

O pacote fica em `dist/`. Entre nessa pasta para instalá-lo com o mesmo comando da seção de instalação. A sessão fica em `${XDG_STATE_HOME:-$HOME/.local/state}/best-linux-editor/session.sqlite3` e é preservada ao atualizar o pacote.

## Releases automáticas

O GitHub Actions usa [Conventional Commits](https://www.conventionalcommits.org/pt-br/v1.0.0/) para publicar uma tag `vX.Y.Z` e um pacote `.deb` por commit de release no histórico principal de `main`. A primeira versão parte de `0.1.0`.

- `fix: corrige o salvamento` incrementa o patch.
- `feat: adiciona busca` incrementa a versão menor e zera o patch.
- `feat!: altera os atalhos` ou um rodapé `BREAKING CHANGE:` incrementa a versão maior e zera os demais números.

Commits como `docs:` e `chore:` só geram release se indicarem uma mudança incompatível. Para PRs integrados com squash, use o formato no título do commit resultante. Em um merge convencional, o commit de merge precisa carregar a mensagem de release.

Cada pacote é testado e publicado em ordem. Se uma etapa falhar, a execução para naquela versão e uma nova execução retoma após a tag estável mais recente no histórico principal. O próximo incremento parte da maior versão estável desse histórico.

O workflow usa o token padrão do GitHub Actions. Se uma release apontar para um commit anterior com arquivos de workflow diferentes dos que estão na ponta de `main`, o GitHub pode exigir um token com permissão de escrita em `Contents` e `Workflows`. Nesse caso, configure o segredo `RELEASE_TOKEN` para permitir que a execução seja retomada.
