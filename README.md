# Best Linux Editor

Editor de texto simples para Linux Mint 22.3 Cinnamon. As abas abertas e suas alterações reaparecem quando você abre o editor de novo, inclusive após reiniciar. Use **Salvar** ou **Salvar como** para gravar em um arquivo.

## Instalação

```sh
sudo apt install ./dist/best-linux-editor_0.1.0_amd64.deb
```

Abra **Best Linux Editor** pelo menu do Cinnamon. Para abrir um arquivo pelo terminal, use `best-linux-editor caminho.txt`.

## Compilação

```sh
sudo apt install build-essential pkg-config libgtk-4-dev libsqlite3-dev desktop-file-utils
make check package
```

O pacote fica em `dist/`. A sessão fica em `${XDG_STATE_HOME:-$HOME/.local/state}/best-linux-editor/session.sqlite3` e é preservada ao atualizar o pacote.
