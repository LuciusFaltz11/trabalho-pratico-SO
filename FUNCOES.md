# Descritor das funções — `myfs.c`

Documento de estudo e apresentação do Trabalho Prático de Sistemas Operacionais (UFJF, DCC). Descreve **todas** as funções de `myfs.c`: o que cada uma faz, o que recebe, o que devolve e quem a chama.

O layout do disco, o superbloco e as decisões de projeto estão no relatório (`RELATORIO.md`). Este arquivo é o mapa das funções.

Autores da implementação: Lucius Faltz Lassarote da Silva e Yan Vieira Guimarães.

## Como apresentar

Uma ordem que cabe numa apresentação de uns 10 minutos:

1. `installMyFS` — o MyFS entra no simulador.
2. `myFSFormat` — o disco ganha superbloco, i-nodes, mapa de bits e a raiz.
3. `myFSxMount` — o volume passa a valer na memória.
4. `myFSOpen`, `myFSWrite`, `myFSRead`, `myFSClose` — o ciclo de um arquivo.
5. As cinco funções do esqueleto (`myFSOpenDir` até `myFSCloseDir`) — estão no PDF riscadas e devolvem `-1`.
6. Se sobrar tempo: `resolvePath`, `ioBytes` e o par `allocBlock` / `ensureBlocks`, que são o miolo.

As funções `static` não aparecem no menu. Elas existem para as funções públicas não repetirem o mesmo trabalho.

## Estado que todas elas compartilham

| Nome | O que guarda |
|---|---|
| `volumeSuperblock` | Cópia em memória do superbloco do volume atual |
| `isFileSystemMounted` | 1 depois de uma montagem bem-sucedida |
| `mountedDisk` | Ponteiro do disco montado |
| `openFiles[MAX_FDS]` | Um descritor por posição; o número visível ao VFS é o índice + 1 |
| `isFileSystemRegistered` | Evita registrar o MyFS duas vezes |
| `nextFreeInodeHint` | Por onde a busca do próximo i-node livre recomeça |

Um descritor aberto (`OpenFile`) guarda: se está em uso (`isOpen`), o tipo (`fileType`), o i-node (`inodeNumber`), o cursor (`currentOffset`) e o disco (`disk`).

## Convenção de retorno

- Funções da API de arquivo (`myFSOpen`, `myFSRead`, `myFSWrite`, `myFSClose`, `myFSFormat`) devolvem **-1** em erro. `myFSFormat` devolve a quantidade de blocos de dados em caso de sucesso. `myFSOpen` devolve o descritor (≥ 1). Leitura e escrita devolvem a quantidade de bytes.
- `myFSxMount` segue o VFS: **1** sucesso, **0** falha. Não usa `-1`.
- `myFSIsIdle` devolve **1** se o disco está ocioso e **0** se ainda há descritor aberto nele.
- Várias funções internas devolvem **0** como “não achei” ou “falhou”, porque o endereço 0 e o i-node 0 não são objetos válidos neste sistema.

---

## 1. Registro no simulador

### `installMyFS`

```c
int installMyFS(void);
```

Única função declarada em `myfs.h`. O `main` a chama no começo do programa.

**O que faz.** Zera a tabela `openFiles` e entrega ao VFS a estrutura `myfsInfo`: identificador 1, nome `"MyFS"` e os ponteiros das doze operações. Se o registro já aconteceu nesta execução, devolve 0 sem chamar o VFS de novo.

**Retorno.** O que `vfsRegisterFS` devolver (0 em sucesso, -1 se a tabela de sistemas do VFS estiver cheia).

**Chama.** `vfsRegisterFS`.

---

## 2. API pedida pelo enunciado

### `myFSFormat`

```c
int myFSFormat(Disk *d, unsigned int blockSize);
```

Formata `d` com blocos de `blockSize` bytes. `main.c` já multiplicou a quantidade de setores digitada no menu por 512, então `blockSize` chega em bytes.

**Passos.**

1. Recusa disco nulo, bloco de tamanho 0, disco que está montado ou disco que ainda tem descritor aberto.
2. `computeLayout` calcula onde ficam i-nodes, mapa de bits e dados.
3. `saveSuperblock` grava o setor 0.
4. `zeroSectors` zera o setor 1 (reservado) e o mapa de bits (tudo livre).
5. `initInodeArea` numera cada i-node na área que começa no setor 2.
6. `createRoot` cria o diretório raiz no i-node 1, com um bloco.
7. Grava o superbloco de novo, porque a raiz consumiu um bloco e `freeDataBlocks` mudou.

**Retorno.** Quantidade de blocos de dados do volume, ou -1. Esse número inclui o bloco da raiz: é a capacidade, não a quantidade ainda livre.

**Chama.** `computeLayout`, `saveSuperblock`, `zeroSectors`, `initInodeArea`, `createRoot`.

### `myFSxMount`

```c
int myFSxMount(Disk *d, int x);
```

`x == 1` monta. `x == 0` desmonta. Qualquer outro `x` falha.

**Montagem.** Recusa se já existe um volume montado. `loadSuperblock` lê o setor 0. `superblockSane` confere magic, tamanhos e se o layout cabe no disco. O i-node da raiz tem de ser diretório e ter pelo menos um bloco. `recountFree` reconta os bits livres e substitui o contador gravado. Só então `mountedDisk` e `isFileSystemMounted` passam a valer, e o superbloco atualizado é gravado. Se essa gravação falhar, a montagem é desfeita na memória.

**Desmontagem.** Só vale para o disco que está montado, e só se `myFSIsIdle` for verdadeiro. Grava o superbloco e esquece o volume.

**Retorno.** 1 ou 0. Nunca -1.

**Chama.** `loadSuperblock`, `superblockSane`, `recountFree`, `saveSuperblock`, `myFSIsIdle`.

### `myFSIsIdle`

```c
int myFSIsIdle(Disk *d);
```

Percorre `openFiles`. Se algum descritor aberto aponta para `d`, o disco não está ocioso.

**Retorno.** 1 ocioso, 0 ocupado ou disco nulo.

**Quem chama.** O VFS, antes de desmontar, e o próprio `myFSxMount`.

### `myFSOpen`

```c
int myFSOpen(Disk *d, const char *path);
```

Abre um arquivo regular para leitura e escrita. O cursor nasce em 0. Abrir de novo não apaga o conteúdo.

**Passos.** Exige volume montado e o mesmo disco da montagem. `resolvePath` percorre o caminho pedindo `FILETYPE_REGULAR` e com criação ligada: se o último nome não existir e os diretórios anteriores existirem, o arquivo é criado. `allocFd` reserva um descritor.

Na prática o único diretório que existe é a raiz, porque as funções de diretório do menu devolvem -1. Caminhos como `/hello` funcionam. Caminhos como `/pasta/arquivo` falham, porque `pasta` não é criada no meio do caminho.

**Retorno.** Descritor de 1 a `MAX_FDS`, ou -1.

**Chama.** `resolvePath`, `allocFd`.

### `myFSRead`

```c
int myFSRead(int fd, char *buf, unsigned int nbytes);
```

Lê até `nbytes` a partir do cursor do descritor e avança o cursor pelo que foi lido.

**Passos.** `fdGet` exige descritor de arquivo regular deste volume. `readBytes` não passa do tamanho gravado no i-node. No fim do arquivo a leitura devolve 0, que no simulador aparece como fim de arquivo.

**Retorno.** Bytes lidos, 0 no fim, ou -1.

**Chama.** `fdGet`, `readBytes`.

### `myFSWrite`

```c
int myFSWrite(int fd, const char *buf, unsigned int nbytes);
```

Escreve `nbytes` a partir do cursor e avança o cursor.

**Passos.** Mesma checagem de descritor da leitura. `writeBytes` aloca blocos se o arquivo precisar crescer, preenche com zero o buraco entre o tamanho antigo e o cursor (se a escrita começar depois do fim) e atualiza o tamanho no i-node.

Não existe `lseek`. Depois de uma escrita, uma leitura no mesmo descritor continua do ponto em que a escrita parou. Para reler o arquivo é preciso fechar e abrir de novo.

**Retorno.** Bytes escritos, ou -1. Escrita de 0 bytes devolve 0.

**Chama.** `fdGet`, `writeBytes`.

### `myFSClose`

```c
int myFSClose(int fd);
```

Repassa para `closeCommon` com tipo arquivo regular.

**Retorno.** 0, ou -1 se o descritor não for um arquivo regular aberto.

---

## 3. Funções do esqueleto (riscadas no PDF)

O enunciado risca, em vermelho, `myFSOpenDir`, `myFSReadDir`, `myFSLink`, `myFSUnlink` e `myFSCloseDir`. Elas ficaram como vieram no esqueleto: o comentário original em português e `return -1`. Os parâmetros não são usados. O aviso do compilador sobre parâmetro não usado é esperado.

Por isso o menu de diretórios do simulador falha. Criar, listar, linkar e apagar pelo menu não está implementado. A raiz e os nomes dentro dela continuam existindo por dentro, porque `myFSOpen` precisa deles.

| Função | O que o comentário do esqueleto promete | O que o código faz |
|---|---|---|
| `myFSOpenDir(Disk *d, const char *path)` | Abre ou cria um diretório e devolve um descritor | Devolve -1 |
| `myFSReadDir(int fd, char *filename, unsigned int *inumber)` | Lê uma entrada na posição do cursor | Devolve -1 |
| `myFSLink(int fd, const char *filename, unsigned int inumber)` | Acrescenta uma entrada apontando para um i-node | Devolve -1 |
| `myFSUnlink(int fd, const char *filename)` | Remove uma entrada pelo nome | Devolve -1 |
| `myFSCloseDir(int fd)` | Fecha um diretório | Devolve -1 |

---

## 4. Descritores abertos

### `allocFd`

```c
static int allocFd(Disk *disk, unsigned int inodeNumber, unsigned int fileType);
```

Procura a primeira vaga em `openFiles`, preenche tipo, i-node, cursor 0 e disco.

**Retorno.** Número do descritor (índice + 1), ou -1 se os 128 estiverem ocupados.

**Quem chama.** `myFSOpen`.

### `fdGet`

```c
static OpenFile *fdGet(int fileDescriptor, unsigned int expectedFileType);
```

Traduz o número do VFS para a posição do vetor. Exige sistema montado, índice entre 1 e `MAX_FDS`, descritor aberto no disco montado e, se `expectedFileType` não for 0, o tipo certo.

**Retorno.** Ponteiro para o `OpenFile`, ou `NULL`.

**Quem chama.** `myFSRead`, `myFSWrite`, `closeCommon`.

### `openCount`

```c
static int openCount(unsigned int inodeNumber);
```

Conta quantos descritores abertos, neste disco montado, apontam para o mesmo i-node.

**Quem chama.** `closeCommon`, para não liberar um i-node que outro descritor ainda usa.

### `closeCommon`

```c
static int closeCommon(int fileDescriptor, unsigned int fileType);
```

Marca o descritor como fechado. Carrega o i-node e, se a contagem de referências for 0 e nenhum outro descritor apontar para ele, chama `releaseInode`.

Na criação, `createObject` grava referência 1. Como `myFSUnlink` é o esqueleto e nunca decrementa essa contagem, fechar um arquivo normal só solta o descritor. O i-node e os blocos permanecem.

**Retorno.** 0, ou -1 se `fdGet` recusar o descritor. Se o i-node não carregar, o descritor já foi fechado e a função devolve 0.

**Quem chama.** `myFSClose`.

---

## 5. Caminho, nome e criação

### `nextComponent`

```c
static const char *nextComponent(const char *path, char *componentName);
```

Pula barras e copia o próximo pedaço do caminho para `componentName`, sem a barra. `"/a/b"` na primeira chamada produz `"a"` e devolve o ponteiro em `"/b"`.

**Retorno.** Ponteiro para o resto do caminho. `NULL` se o componente passar de `MAX_FILENAME_LENGTH` (255). Componente vazio (`componentName[0] == '\0'`) significa fim do caminho.

**Quem chama.** `resolvePath`.

### `resolvePath`

```c
static int resolvePath(Disk *disk, const char *path,
                       unsigned int expectedFileType, int createIfMissing,
                       unsigned int *resolvedInodeNumber);
```

Anda da raiz até o último componente.

**Regras.**

- Caminho vazio falha. Caminho que é só barras (`"/"`) resolve a raiz, e só se o tipo esperado for diretório.
- `"."` permanece no diretório atual. `".."` sobe para o i-node guardado em `groupOwner`. Na raiz, o pai é a própria raiz.
- Cada componente do meio tem de ser diretório.
- O último componente tem de ter `expectedFileType`.
- Se o último não existir, `createIfMissing` estiver ligado e o tipo esperado não for 0, `createObject` cria esse objeto no diretório atual. Componentes do meio nunca são criados.
- Barra no final (`/docs/`) só é aceita quando o tipo esperado é diretório.

**Retorno.** 0 e o i-node em `resolvedInodeNumber`, ou -1.

**Chama.** `nextComponent`, `objectType`, `lookupName`, `createObject`.

**Quem chama.** `myFSOpen`, pedindo arquivo regular e criação ligada.

### `objectType`

```c
static int objectType(Disk *disk, unsigned int inodeNumber, unsigned int *fileType);
```

Carrega o i-node, copia o tipo (`FILETYPE_REGULAR` ou `FILETYPE_DIR`) e libera a struct.

**Retorno.** 0, ou -1 se o i-node não carregar.

### `lookupName`

```c
static int lookupName(Disk *disk, unsigned int directoryInodeNumber,
                      const char *entryName, unsigned int *childInodeNumber);
```

Lê o diretório de `dirEntrySize()` em `dirEntrySize()` bytes. Entrada com i-node 0 é vaga e é pulada. Compara o nome com `strcmp`.

**Retorno.** 1 e o i-node do filho se achou; 0 se percorreu o diretório sem achar; -1 se o i-node não é diretório ou a leitura falha.

**Chama.** `ioBytes`, `unpackEntry`.

### `dirInsert`

```c
static int dirInsert(Disk *disk, unsigned int directoryInodeNumber,
                     const char *entryName, unsigned int childInodeNumber);
```

Insere um nome num diretório.

**Regras.** Recusa nome vazio, nome maior que 255 ou nome com `/`. Recusa se o nome já existe. Reaproveita a primeira vaga (i-node 0). Sem vaga, acrescenta a entrada no fim com `writeBytes`, o que pode crescer o diretório.

**Retorno.** 0, ou -1.

**Chama.** `ioBytes`, `packEntry`, `unpackEntry`, `writeBytes`.

**Quem chama.** `createObject`.

### `createObject`

```c
static unsigned int createObject(Disk *disk, unsigned int parentInodeNumber,
                                 const char *entryName, unsigned int fileType);
```

Cria arquivo ou diretório dentro de um diretório que já existe.

**Passos.**

1. Recusa `"."` e `".."`.
2. `allocInode` escolhe um i-node livre.
3. `allocBlock` dá a ele um bloco zerado. Sem esse bloco, `inodeFindFreeInode` trataria o i-node como livre.
4. Grava tipo, tamanho 0, uma referência, dono 0, permissão 0777. O campo `groupOwner` recebe o i-node do pai, para `".."` funcionar.
5. `dirInsert` publica o nome. Se a inserção falhar, `releaseInode` devolve o i-node e o bloco.

**Retorno.** Número do i-node novo, ou 0.

**Quem chama.** `resolvePath`.

### `packEntry` e `unpackEntry`

```c
static void packEntry(unsigned char *destination, unsigned int inodeNumber, const char *entryName);
static void unpackEntry(const unsigned char *source, unsigned int *inodeNumber, char *entryName);
```

Uma entrada de diretório tem tamanho fixo: 4 bytes de i-node (`ul2char` / `char2ul`) e 256 bytes de nome (255 mais o `\0`). I-node 0 nessa entrada significa vaga.

`packEntry` zera o registro antes de copiar. `unpackEntry` garante o terminador no último byte do nome.

### `dirEntrySize`

```c
static unsigned int dirEntrySize(void);
```

Devolve `MYFS_ENTRY_SIZE`, que é `sizeof(unsigned int) + MAX_FILENAME_LENGTH + 1` (260 bytes nesta máquina).

---

## 6. Leitura e escrita de bytes

### `ioBytes`

```c
static int ioBytes(Disk *disk, Inode *inode, unsigned int byteOffset,
                   char *buffer, unsigned int byteCount, int isWriting);
```

Copia `byteCount` bytes entre `buffer` e o arquivo, a partir de `byteOffset`. `isWriting == 1` grava; 0 lê.

**Como acha o setor.** O deslocamento vira índice de bloco (`byteOffset / blockSizeBytes`), deslocamento dentro do bloco e, dentro dele, setor e deslocamento no setor de 512 bytes. `blockAddress` entrega o LBA do primeiro setor do bloco. Cada iteração move no máximo o que falta para completar o setor.

Não altera o tamanho do i-node e não aloca bloco. Se o bloco pedido não existir, falha.

**Retorno.** Bytes transferidos, ou -1. Zero bytes pedidos devolve 0.

**Quem chama.** `readBytes`, `writeBytes` (inclusive para preencher buracos), `lookupName`, `dirInsert`.

### `readBytes`

```c
static int readBytes(Disk *disk, Inode *inode, unsigned int byteOffset,
                     char *buffer, unsigned int byteCount);
```

Limita a leitura ao tamanho do arquivo. Se `byteOffset` já está no fim ou além dele, devolve 0. Se o pedido passaria do fim, encurta `byteCount`.

**Chama.** `ioBytes`.

### `writeBytes`

```c
static int writeBytes(Disk *disk, Inode *inode, unsigned int byteOffset,
                      const char *buffer, unsigned int byteCount);
```

Garante blocos até o maior entre o tamanho antigo e `byteOffset + byteCount`. Se o cursor está à frente do tamanho, preenche o intervalo com zeros, um setor por vez. Grava o buffer. Se o fim da escrita passa do tamanho antigo, atualiza o tamanho e chama `inodeSave`.

**Retorno.** Bytes gravados, ou -1.

**Chama.** `ensureBlocks`, `ioBytes`.

### `ensureBlocks`

```c
static int ensureBlocks(Disk *disk, Inode *inode, unsigned int sizeNeededBytes);
```

Converte o tamanho em quantidade de blocos (arredondando para cima). Tamanho 0 ainda exige 1 bloco. Enquanto faltarem blocos, `allocBlock` e `inodeAddBlock`. Se `inodeAddBlock` falhar, o bloco recém-alocado é devolvido com `freeBlock`.

**Retorno.** 0, ou -1.

### `blockAddress`

```c
static unsigned int blockAddress(Disk *disk, Inode *inode, unsigned int blockIndex);
```

Só chama `inodeGetBlockAddr` depois de `chainReaches`. Sem isso, pedir um bloco cuja extensão ainda não existe faria a API de i-node percorrer uma extensão inexistente.

**Retorno.** LBA do primeiro setor do bloco, ou 0.

### `chainReaches`

```c
static int chainReaches(Disk *disk, Inode *inode, unsigned int blockIndex);
```

Os 8 primeiros índices cabem no próprio i-node. Do 9º em diante, a função segue a lista `next` e confere se a extensão que guardaria aquele índice existe. Libera cada extensão que carregou.

**Retorno.** 1 se a cadeia alcança o índice, 0 se não.

### `countAllocatedBlocks`

```c
static unsigned int countAllocatedBlocks(Disk *disk, Inode *inode);
```

Conta endereços consecutivos não nulos, primeiro nos 8 diretos e depois nas extensões, parando no primeiro buraco. O limite do laço evita um laço infinito se a cadeia vier corrompida.

**Quem chama.** `ensureBlocks`, `releaseInode`.

### `extSlots`

```c
static unsigned int extSlots(void);
```

Calcula quantos endereços cabem num i-node de extensão: quantidade de `unsigned int` do registro menos 2 (número do i-node e ponteiro `next`). Com o i-node de 64 bytes da base, são 14 endereços.

**Quem chama.** `chainReaches` e, por tabela, quem precisa saber se o bloco N já tem extensão.

---

## 7. Blocos e mapa de bits

O mapa fica depois da área de i-nodes. O bit 0 (o menos significativo do byte) é o primeiro bloco. Bit 1 = ocupado, bit 0 = livre. O índice do bloco vira LBA assim:

`dataStartSector + blockIndex * sectorsPerBlock`

### `bitmapSet`

```c
static int bitmapSet(Disk *disk, unsigned int blockIndex, int isOccupied);
```

Lê o setor do mapa que contém o bit, liga ou desliga a máscara `1 << (blockIndex % 8)` e grava o setor de volta.

**Retorno.** 0, ou -1 se o índice ou a leitura/escrita falhar.

### `bitmapIsUsed`

```c
static int bitmapIsUsed(Disk *disk, unsigned int blockIndex, int *isOccupied);
```

Mesma conta de `bitmapSet`, só para ler. Escreve 0 ou 1 em `*isOccupied`.

**Retorno.** 0, ou -1.

### `recountFree`

```c
static unsigned int recountFree(Disk *disk);
```

Percorre todos os blocos de dados e conta os bits livres. Se alguma leitura falhar, devolve o contador que já estava no superbloco, para não trocar um número gravado por uma contagem incompleta.

**Quem chama.** A montagem, que trata o mapa como fonte da verdade.

### `allocBlock`

```c
static unsigned int allocBlock(Disk *disk);
```

Varre o mapa do bloco 0 em diante. No primeiro livre, zera cada setor do bloco, marca o bit como ocupado e decrementa `freeDataBlocks`.

**Retorno.** LBA do primeiro setor do bloco. 0 significa disco cheio ou falha. Nenhum bloco de dados começa no setor 0.

**Quem chama.** `ensureBlocks`, `createObject`, `createRoot`.

### `freeBlock`

```c
static int freeBlock(Disk *disk, unsigned int firstSectorAddress);
```

Converte o LBA de volta para índice. Recusa endereço fora da área de dados ou não alinhado ao tamanho do bloco. Se o bit já está livre, devolve 0. Senão desliga o bit e incrementa `freeDataBlocks`. Não apaga os bytes do bloco; a próxima `allocBlock` zera.

**Retorno.** 0, ou -1.

**Quem chama.** `ensureBlocks` (desfaz alocação), `releaseInode`, `createRoot` se `inodeAddBlock` falhar.

### `zeroSectors`

```c
static int zeroSectors(Disk *disk, unsigned int firstSector, unsigned int sectorCount);
```

Grava `sectorCount` setores com zeros a partir de `firstSector`. A formatação de baixo nível tinha preenchido o disco com espaços (`0x20`); esta função é o que torna o setor 1 e o mapa de bits realmente zerados.

**Retorno.** 0, ou -1.

---

## 8. I-nodes

### `initInodeArea`

```c
static int initInodeArea(Disk *disk);
```

Para cada setor da área de i-nodes, monta um buffer zerado e grava, em cada um dos 8 registros, o número do i-node no campo que a API espera (os 4 bytes anteriores ao ponteiro `next`). O primeiro i-node do primeiro setor dessa área é o número 1.

Não usa `inodeCreate` em cada um: escrever o número direto deixa o restante do registro em zero, que é o estado livre.

**Retorno.** 0, ou -1.

**Quem chama.** `myFSFormat`.

### `allocInode`

```c
static unsigned int allocInode(Disk *disk);
```

Varre a tabela a partir de `nextFreeInodeHint`, com volta ao início. Livre significa, ao mesmo tempo: primeiro endereço de bloco 0, tipo 0 e referências 0. A API sozinha consideraria livre qualquer i-node com primeiro bloco 0; os outros dois testes evitam reaproveitar um registro pela metade.

Atualiza a dica para o número seguinte ao escolhido.

**Retorno.** Número ≥ 1, ou 0 se a tabela acabou ou um `inodeLoad` falhou.

### `releaseInode`

```c
static int releaseInode(Disk *disk, unsigned int inodeNumber);
```

Recusa o i-node da raiz. Libera cada bloco contado por `countAllocatedBlocks` e chama `inodeClear`, que devolve o registro ao estado livre (e solta extensões pela API).

**Retorno.** 0, ou -1.

**Quem chama.** `createObject` quando a inserção do nome falha, e `closeCommon` quando a referência já é 0.

### `createRoot`

```c
static int createRoot(Disk *disk);
```

Carrega o i-node 1, aloca um bloco, marca tipo diretório, tamanho 0, uma referência, permissão 0777. O pai da raiz é ela mesma (`groupOwner = 1`). Ajusta `rootInodeNumber` e faz a próxima busca de i-node livre começar em 2.

**Retorno.** 0, ou -1.

**Quem chama.** `myFSFormat`, depois da área de i-nodes já numerada.

---

## 9. Superbloco e layout

O setor 0 guarda 12 `unsigned int`, nesta ordem: magic, tamanho do bloco, setores por bloco, total de setores, setores de i-node, total de i-nodes, início do mapa, setores do mapa, início dos dados, total de blocos, blocos livres, i-node da raiz.

### `saveSuperblock`

```c
static int saveSuperblock(Disk *disk);
```

Copia `volumeSuperblock` para um vetor, grava cada campo com `ul2char` (little-endian, igual aos i-nodes) e escreve o setor 0. O resto do setor fica zero.

**Retorno.** 0, ou -1.

**Quem chama.** `myFSFormat`, montagem e desmontagem.

### `loadSuperblock`

```c
static int loadSuperblock(Disk *disk, Superblock *destination);
```

Operação inversa: lê o setor 0 com `char2ul` para `destination`. Não mexe em `volumeSuperblock`. Quem decide copiar para a variável global é a montagem, depois de `superblockSane` aceitar o conteúdo.

**Retorno.** 0, ou -1.

### `superblockSane`

```c
static int superblockSane(Disk *disk, const Superblock *superblock);
```

Confere, antes de aceitar um disco como MyFS:

- magic `0x4D594653`;
- bloco múltiplo de 512 e coerente com `sectorsPerBlock`;
- há blocos, i-nodes e mapa;
- a raiz está entre 1 e `totalInodes`;
- `totalSectors` é exatamente `diskGetNumSectors`;
- mapa e área de dados cabem no disco;
- os dados começam depois da área de i-nodes.

**Retorno.** 1 se passou, 0 se algum teste falhou.

### `computeLayout`

```c
static int computeLayout(unsigned int totalSectors, unsigned int blockSizeBytes,
                         Superblock *layout);
```

Escolhe a divisão do disco na formatação.

**Conta.** Começa oferecendo cerca de 1/8 dos setores para i-nodes (mínimo 1 setor, 8 i-nodes). O setor 0 e o setor 1 ficam de fora dessa conta. O que sobra vira mapa de bits mais dados. O mapa precisa de um bit por bloco de dados, e os dados precisam caber em blocos inteiros. Se a conta não fecha, diminui um setor de i-node e tenta de novo. Disco com menos de 4 setores é recusado.

Preenche `layout` com magic, tamanhos, inícios e `freeDataBlocks = totalDataBlocks`. A raiz ainda não consumiu bloco; `createRoot` faz isso depois.

**Retorno.** 0, ou -1 se não houver jeito de caber um bloco de dados.

**Quem chama.** `myFSFormat`.

---

## 10. Quem chama quem

```mermaid
flowchart TD
  install["installMyFS"] --> vfs["vfsRegisterFS"]
  format["myFSFormat"] --> layout["computeLayout"]
  format --> save["saveSuperblock"]
  format --> zero["zeroSectors"]
  format --> init["initInodeArea"]
  format --> root["createRoot"]
  root --> allocB["allocBlock"]
  mount["myFSxMount"] --> load["loadSuperblock"]
  mount --> sane["superblockSane"]
  mount --> recount["recountFree"]
  mount --> idle["myFSIsIdle"]
  open["myFSOpen"] --> resolve["resolvePath"]
  open --> fd["allocFd"]
  resolve --> next["nextComponent"]
  resolve --> look["lookupName"]
  resolve --> create["createObject"]
  create --> allocI["allocInode"]
  create --> allocB
  create --> insert["dirInsert"]
  read["myFSRead"] --> get["fdGet"]
  read --> rb["readBytes"]
  write["myFSWrite"] --> get
  write --> wb["writeBytes"]
  wb --> ensure["ensureBlocks"]
  wb --> io["ioBytes"]
  rb --> io
  ensure --> allocB
  close["myFSClose"] --> common["closeCommon"]
  common --> get
```

---

## 11. Roteiro curto para a banca

**Formatação.** `myFSFormat` não escreve arquivo nenhum. Ela desenha o disco (`computeLayout`), zera mapa e setor reservado, numera i-nodes e cria a raiz com um bloco, porque i-node sem bloco seria visto como livre.

**Montagem.** O magic `MYFS` e a checagem de `superblockSane` impedem montar um disco de outro sistema. O mapa de bits é recontado; o número de blocos livres gravado no superbloco é só um cache.

**Arquivo.** `myFSOpen("/hello")` cai em `resolvePath`, não acha o nome na raiz, `createObject` pega o i-node 2 e um bloco, `dirInsert` grava a entrada de 260 bytes. `myFSWrite` cresce o arquivo por `ensureBlocks` e grava setor a setor em `ioBytes`. O cursor anda. `myFSClose` só libera o descritor.

**Diretório no menu.** As cinco funções riscadas devolvem -1. Dá para dizer isso com uma frase e seguir para o ciclo de arquivo, que é o que o enunciado em preto pede.

**Persistência.** Desmontar grava o superbloco. Montar de novo lê o mesmo setor 0, confere a raiz e relê `/hello` do bloco que o i-node ainda aponta.
