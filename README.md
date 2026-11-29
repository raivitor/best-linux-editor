# Best Linux Editor

Editor de texto simples para Linux Mint 22.3 Cinnamon. As abas abertas e suas alterações reaparecem quando você abre o editor de novo, inclusive após reiniciar. Use **Salvar** ou **Salvar como** para gravar em um arquivo.

## Instalação

```sh
sudo apt install ./dist/best-linux-editor_0.1.0_amd64.deb
```

Abra **Best Linux Editor** pelo menu do Cinnamon ou execute `ble` no terminal. Para abrir um arquivo, use `ble caminho.txt`. O comando `best-linux-editor` também funciona.

## Compilação

```sh
sudo apt install build-essential pkg-config libgtk-4-dev libsqlite3-dev desktop-file-utils
make check check-package
```

Para testar os cliques e o salvamento das abas em uma tela virtual, instale `xvfb`, `xauth` e `xdotool` e execute `make check-ui`.

O pacote fica em `dist/`. A sessão fica em `${XDG_STATE_HOME:-$HOME/.local/state}/best-linux-editor/session.sqlite3` e é preservada ao atualizar o pacote.
