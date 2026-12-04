# Relatório — MyFS

Sistema de arquivos do Trabalho Prático de Sistemas Operacionais (UFJF, DCC, Prof. Marcelo Moreno). Toda a implementação está em `myfs.c`. Nenhum outro arquivo da base foi alterado, nenhuma assinatura foi mudada e não há cabeçalho novo.

Identificador do sistema no simulador: **1**. Nome exibido no menu: **MyFS**.

## O que o enunciado pede

O simulador já traz disco, i-nodes e um sistema de arquivos virtual (VFS). O trabalho é fazer o MyFS responder a essa API. O programa principal (`main.c`) só fala com o VFS. O VFS chama as funções registradas por `installMyFS`.

Funções pedidas no texto em preto:

| Função | Papel |
|---|---|
| `installMyFS` | Registra o MyFS no VFS |
| `myFSFormat` | Formata um disco com o MyFS |
| `myFSxMount` | Monta (`x = 1`) ou desmonta (`x = 0`) |
| `myFSIsIdle` | Diz se ainda existe arquivo ou diretório aberto |
| `myFSOpen` | Abre um arquivo e o cria se não existir |
| `myFSRead` | Lê a partir do cursor |
| `myFSWrite` | Escreve a partir do cursor |
| `myFSClose` | Fecha um arquivo |

No PDF, dois trechos estão em vermelho e riscados:

1. A frase que diz que o sistema **não precisa** permitir subdiretórios e que só existe a raiz.
2. Os protótipos `myFSOpenDir`, `myFSReadDir`, `myFSLink`, `myFSUnlink` e `myFSCloseDir`.

Esses itens não são obrigatórios. Mesmo assim eles foram implementados. A frase riscada era justamente o limite “só a raiz”; sem esse limite, um caminho como `/home/moreno/doc1` (o exemplo do próprio simulador) precisa de diretórios. As cinco funções já existem no esqueleto e o menu **di[R]ectory operations** do simulador chama todas elas. Deixá-las devolvendo erro faria o menu de diretórios inútil e impediria criar a pasta antes de abrir o arquivo. O comportamento implementado está descrito nas seções de diretório abaixo. Quem for avaliar só as operações de arquivo pode ignorar o menu de diretórios: abrir, ler, escrever e fechar um arquivo na raiz (`/nome`) não depende de chamar essas funções manualmente.

## Restrições que vieram prontas na base

Estas regras não estão no PDF em forma de layout, mas estão no código fornecido e mandam no desenho do MyFS.

- O desenvolvimento fica só em `myfs.c`. Dá para usar `disk.h`, `inode.h`, `vfs.h`, `util.h` e a biblioteca padrão de C.
- A área de i-nodes **começa no setor 2**. Isso está fixo em `inode.c` (`INODE_BEGINSECTOR`). O setor 0 e o setor 1 são os únicos que sobram antes dos i-nodes.
- Cada i-node ocupa 16 `unsigned int` (64 bytes nesta máquina). Cabem **8 i-nodes por setor** de 512 bytes.
- O primeiro i-node guarda **8 endereços de bloco**. Se o arquivo precisa de mais, `inodeAddBlock` cria sozinho um i-node de extensão. Na extensão, os 14 `unsigned int` úteis viram endereços (os dois últimos campos do registro continuam sendo o número do i-node e o ponteiro `next`).
- `inodeFindFreeInode` considera livre o i-node cujo **primeiro endereço de bloco é 0**. Um arquivo vazio, sem bloco nenhum, seria reaproveitado como se não existisse. Por isso todo objeto criado (arquivo ou diretório, inclusive a raiz) recebe pelo menos um bloco, mesmo com tamanho 0.
- `inodeCreate` exige número ≥ 1. O i-node 0 não existe. A raiz é o i-node **1**.
- Não existe `lseek`, `truncate` nem `rename` na API. O cursor só anda para a frente, por leitura ou escrita.
- O VFS guarda no máximo 4 sistemas registrados e o simulador monta um único disco como raiz. O MyFS também só mantém um volume montado por vez.
- `vfsRegisterFS`, do jeito que foi entregue, devolve **0** em caso de sucesso e **-1** se a tabela estiver cheia. O comentário fala em “slot”, mas a função não devolve o índice. `installMyFS` repassa esse retorno.
- Os descritores do VFS começam em **1**. O MyFS usa o intervalo `1 .. MAX_FDS` (128).

A formatação de baixo nível enche cada setor com o caractere espaço (`0x20`), não com zero. Nada pode ser interpretado como “zerado” antes de o MyFS escrever por cima.

## Ideia geral

O MyFS é um sistema de arquivos com i-nodes, blocos de tamanho escolhido na formatação e diretórios hierárquicos a partir de uma raiz. Não há tabela FAT: o i-node aponta para os blocos do arquivo, em ordem.

Um bloco é uma sequência contígua de setores. O tamanho do bloco, em bytes, tem de ser múltiplo de 512. No menu do simulador o usuário digita a quantidade de **setores** por bloco; `main.c` multiplica por 512 antes de chamar `myFSFormat`. Digitar `2` formata com blocos de 1024 bytes.

O endereço guardado no i-node é o **LBA do primeiro setor** do bloco. Os setores seguintes do mesmo bloco são `endereço + 1`, `endereço + 2`, e assim por diante. O endereço 0 nunca é um bloco de dados, porque o setor 0 é o superbloco. Zero dentro do i-node significa “esta posição está vazia”.

Há quatro regiões no disco:

```
setor 0                         superbloco
setor 1                         reservado (zerado)
setores 2 .. 2+N-1              i-nodes
setores seguintes               mapa de bits dos blocos livres
restante, alinhado ao bloco     dados (arquivos e diretórios)
```

O setor 1 fica reservado só porque a API obriga os i-nodes a começarem no setor 2. Ele é gravado com zeros na formatação e não é lido depois.

## Superbloco

O superbloco ocupa o setor 0. São 12 inteiros sem sinal, gravados com `ul2char` / lidos com `char2ul`, a mesma convenção little-endian dos i-nodes. No dump hexadecimal do simulador, o inteiro `0x4D594653` aparece como os bytes `53 46 59 4D`.

| Índice | Campo | Conteúdo |
|---|---|---|
| 0 | magic | `0x4D594653` (os quatro caracteres MYFS) |
| 1 | blockSize | tamanho do bloco em bytes |
| 2 | sectorsPerBlock | `blockSize / 512` |
| 3 | totalSectors | setores do disco no momento da formatação |
| 4 | inodeSectors | quantos setores foram reservados para i-nodes |
| 5 | totalInodes | `inodeSectors * 8` |
| 6 | bitmapStart | primeiro setor do mapa de bits |
| 7 | bitmapSectors | tamanho do mapa, em setores |
| 8 | dataStart | primeiro setor da área de dados |
| 9 | totalBlocks | quantidade de blocos de dados |
| 10 | freeBlocks | blocos ainda livres |
| 11 | rootInumber | sempre 1 |

Na montagem o MyFS recusa o disco se a magia não bate, se o tamanho de bloco não é múltiplo de 512, se as regiões saem do disco, ou se o i-node da raiz não é um diretório com pelo menos um bloco. Isso impede montar um disco só com formatação de baixo nível.

`freeBlocks` é recalculado a partir do mapa de bits em toda montagem. O mapa é a fonte da verdade: cada alocação e cada liberação atualizam o bit na hora. O contador do superbloco é regravado na montagem e na desmontagem.

`myFSFormat` devolve `totalBlocks`, o total de blocos de dados do volume. Esse é o “número total de blocos disponíveis” pedido no enunciado: a capacidade do sistema depois da formatação, não o contador de blocos ainda vazios. A raiz consome um desses blocos imediatamente, então a quantidade livre logo após o `format` é `totalBlocks - 1`.

Exemplo medido num disco de 8 cilindros (512 setores, 256 KiB úteis):

| Bloco | I-nodes | Blocos de dados devolvidos por `format` |
|---|---|---|
| 1024 bytes (2 setores) | 512 | 222 |
| 512 bytes (1 setor) | 512 | 445 |

A conta, para quem quiser conferir: um oitavo dos setores vai para i-nodes (mínimo 1 setor), encolhendo se não sobrar espaço para o mapa e para pelo menos um bloco de dados. Com 512 setores, são 64 setores de i-nodes. Sobram `512 - 2 - 64 = 446` setores para mapa e dados. O mapa de 445 blocos cabe em 1 setor. Para blocos de 2 setores, `445 / 2 = 222`.

## Mapa de blocos livres

Um bit por bloco de dados. O bit menos significativo do primeiro byte representa o bloco 0.

- bit 0: livre
- bit 1: ocupado

Na formatação o mapa inteiro é zerado (tudo livre). `allocBlock` percorre o mapa, acha o primeiro bit 0, zera todos os setores daquele bloco e só então marca o bit. Zerar antes de publicar o bloco evita que um diretório novo enxergue lixo da formatação de baixo nível (espaços `0x20`) como se fossem entradas.

O endereço devolvido é:

```
dataStart + indiceDoBloco * sectorsPerBlock
```

`freeBlock` faz o caminho inverso e só incrementa `freeBlocks` se o bit estava realmente ocupado. Liberar duas vezes o mesmo bloco não corrompe o contador.

## I-nodes

Na formatação, cada slot da área de i-nodes é gravado com:

- os 14 campos de itens em zero (sem blocos, tipo 0, tamanho 0, dono 0, referências 0);
- o campo `number` igual ao próprio índice (1, 2, 3, …);
- o campo `next` em zero.

Isso é o mesmo layout que `inodeSave` produziria, calculado a partir de `inodeNumInodesPerSector()` em vez de copiar constantes internas de `inode.c`. Um i-node está livre quando, ao mesmo tempo, o primeiro bloco é 0, o tipo é 0 e o contador de referências é 0. A busca começa num hint e dá a volta na tabela, para não varrer sempre desde o i-node 1.

Um objeto novo passa por esta sequência:

1. Reserva um i-node livre.
2. Reserva um bloco já zerado.
3. Preenche tipo, tamanho 0, referências 1, permissão `0777`, dono 0 e grupo (ver abaixo).
4. Chama `inodeAddBlock`, que grava o endereço no i-node e salva o setor.

O campo que a API chama de **grupo dono** é usado pelo MyFS como o **número do i-node do diretório pai** no momento da criação. A raiz guarda o próprio número (1), então `..` a partir da raiz continua na raiz. Não há campo de pai na estrutura `Inode`; reaproveitar este inteiro evita uma tabela paralela. Permissão e dono são gravados, mas o MyFS não consulta permissão em nenhuma operação: a API não tem usuário autenticado.

Tipos usados, os mesmos de `vfs.h`:

- `FILETYPE_REGULAR` = 64, arquivo
- `FILETYPE_DIR` = 128, diretório

### Mais de oito blocos

Os oito primeiros blocos ficam no i-node original. O nono dispara, dentro de `inodeAddBlock`, a criação de um i-node de extensão. O MyFS não escolhe esse i-node: a função da base chama `inodeFindFreeInode`. O endereço extra passa a ser lido com `inodeGetBlockAddr` no i-node **original**, que percorre a cadeia `next`.

Há um cuidado. `inodeGetBlockAddr` derruba o programa se alguém pedir um índice que cai numa extensão que não existe (ele carrega o i-node 0 e usa o ponteiro). Antes de cada consulta além dos 8 primeiros blocos, o MyFS percorre a cadeia `next` e só chama `inodeGetBlockAddr` se a extensão existir. Este caso foi testado com um arquivo de 9 blocos de 512 bytes (4608 bytes), escrito e lido de volta byte a byte.

`inodeGetBlockAddr` também aloca o i-node de extensão e não o libera. Isso é da base, não do MyFS. Arquivos com até 8 blocos não passam por esse caminho.

Outra limitação da base: se a tabela de i-nodes encher, `inodeFindFreeInode` continua lendo setores de dados até o fim do disco. Um setor de dados cujo primeiro inteiro seja 0 e cujo campo de número pareça um i-node livre pode ser adotado como extensão e corromper o arquivo. Na prática isso só aparece com a tabela de i-nodes esgotada. Com o padrão de um oitavo do disco para i-nodes, um volume de 8 cilindros tem 512 i-nodes.

Ao apagar um arquivo, os blocos de dados são devolvidos ao mapa **antes** de `inodeClear`. `inodeClear` zera o i-node e, recursivamente, as extensões. Os i-nodes de extensão voltam a ficar livres.

## Diretórios

Um diretório é um arquivo cujo tipo é `FILETYPE_DIR`. O conteúdo é uma sequência de entradas de tamanho fixo:

```
unsigned int  inumber     4 bytes, 0 = vaga
char          name[256]   255 caracteres mais o '\0'
```

Tamanho da entrada: 260 bytes. O inteiro também vai para o disco com `ul2char`.

O tamanho do diretório (`inodeGetFileSize`) é o número de bytes ocupados pela tabela, incluindo vagas. Uma vaga tem `inumber` 0. A raiz nasce com tamanho 0 e um bloco já reservado, portanto sem nenhuma entrada.

Inserir um nome:

- se já existe uma entrada com o mesmo nome, a operação falha;
- se existe uma vaga (`inumber` 0) no meio da tabela, ela é reaproveitada;
- senão a entrada é acrescentada no fim, crescendo o diretório e, se preciso, alocando outro bloco.

Remover um nome não compacta a tabela: a entrada vira uma vaga. A próxima criação naquele diretório tende a ocupar essa vaga. Isso foi testado (apagar `f01` e criar `novo` no mesmo diretório).

Não existem entradas gravadas `.` e `..`. O caminho trata esses dois nomes na hora:

- `.` permanece no diretório corrente;
- `..` vai para o pai guardado no campo de grupo do i-node.

`readdir` não lista `.` nem `..`. Lista só nomes reais, pulando vagas. Um diretório vazio devolve logo 0, que significa fim, não erro.

Um diretório só pode ser removido se não tiver nenhuma entrada viva e se não estiver aberto. A raiz não pode ser removida. Link para diretório é recusado: um diretório tem um único nome, o que evita ciclo.

## Caminhos

Toda resolução começa na raiz. O MyFS não tem diretório corrente de processo, então `/arquivo` e `arquivo` são a mesma coisa.

Regras:

- barras repetidas são ignoradas (`//home///a`);
- cada componente tem no máximo 255 caracteres; 256 falha;
- nome vazio no meio do caminho não ocorre, porque as barras são puladas;
- o caminho vazio falha;
- `/` sozinho é a raiz: `opendir` abre a raiz, `open` falha (não é arquivo);
- barra no final só é aceita para diretório (`/home/`);
- se um componente do meio não existe, ou existe e não é diretório, o caminho falha;
- o último componente é criado quando a operação é de criação (`open` cria arquivo, `opendir` cria diretório) e o pai já existe.

`open("/nao/existe")` falha. É preciso criar `/nao` com `opendir` antes. Isso segue o texto das funções: cada uma cria **o** arquivo ou **o** diretório final se ele não existir, não os pais.

Abrir um caminho que já existe não apaga o conteúdo. Não há `O_TRUNC` nesta API. Escrever depois de reabrir começa no offset 0 e cobre o prefixo; o que estiver além do novo fim da escrita permanece. Exemplo testado: `"hello world"` reescrito com `"XY"` fica `"XYllo world"`.

## Descritores e cursor

Cada descritor aberto guarda:

- o disco;
- o número do i-node;
- o tipo (arquivo ou diretório), para impedir `read` num diretório e `readdir` num arquivo;
- o cursor, em bytes, começando em 0.

O descritor **não** guarda uma cópia do i-node. Cada leitura ou escrita carrega o i-node do disco. Dois descritores do mesmo arquivo enxergam o tamanho novo assim que a outra escrita termina. Os cursores são independentes.

Depois de escrever, o cursor fica no byte seguinte ao último escrito, como pede o enunciado. Uma leitura imediata no mesmo descritor devolve 0: é fim de arquivo, não erro. Para ler o que acabou de ser gravado é preciso fechar e abrir de novo. O simulador funciona assim; ele não oferece `lseek`.

Leitura:

- se o cursor já está no tamanho ou além, devolve 0;
- se `nbytes` passaria do fim, lê só o que falta;
- `nbytes == 0` devolve 0;
- ponteiro nulo com `nbytes > 0` devolve -1.

Escrita:

- se o cursor está além do tamanho, o buraco entre o tamanho antigo e o cursor é preenchido com zeros e passa a fazer parte do arquivo;
- blocos novos são pedidos até cobrir o fim da escrita;
- o tamanho cresce para `cursor + nbytes` quando isso ultrapassa o tamanho antigo;
- uma escrita que termina no meio do arquivo não encolhe o arquivo;
- os bytes são gravados setor a setor, lendo o setor, alterando a faixa e escrevendo de volta.

Descritor inválido, descritor de outro tipo, ou operação com o volume desmontado devolve erro (`-1` nas operações de arquivo, `0` em montagem/desmontagem quando a convenção do enunciado é “positivo ou zero”).

## Referências, links e remoção

Todo nome de arquivo é uma referência. O contador do i-node nasce em 1. `myFSLink` cria outro nome para um **arquivo regular** que já existe e soma 1 no contador. Não cria link para diretório, não aceita `.` ou `..`, não aceita nome vazio, nome maior que 255, nome com `/`, nem i-node inexistente ou livre.

`myFSUnlink` apaga o nome. Se o contador chega a zero e ninguém mantém o arquivo aberto, os blocos voltam para o mapa e o i-node é limpo. Se ainda existe descritor aberto, o nome some na hora, mas os blocos ficam até o último `close`. A leitura por esse descritor continua válida. Isso foi testado: unlink com o arquivo aberto, leitura de 1 byte ainda funciona, `close` devolve o espaço, desmontagem só é aceita depois que o descritor fecha.

Diretório não vazio: o nome é recolocado e `unlink` devolve -1. Diretório aberto: a mesma coisa.

## Função por função

### `installMyFS`

Zera a tabela de descritores e registra uma `FSInfo` estática (o ponteiro precisa continuar válido depois do retorno). O `fsid` é o caractere `1`, o nome é `"MyFS"`. Na segunda chamada não registra de novo: devolve 0. Se a tabela do VFS estiver cheia, devolve -1.

No simulador, a formatação e a montagem pedem **Filesystem ID: 1**.

### `myFSIsIdle`

Devolve 1 se nenhum descritor da tabela aponta para aquele `Disk`. Devolve 0 se o ponteiro é nulo ou se existe arquivo ou diretório aberto naquele disco. O VFS consulta esta função antes de desmontar. Com qualquer descritor aberto, `vfsUnmountRoot` falha e a mensagem do simulador é de sistema ocupado.

### `myFSFormat`

Falha (`-1`) quando:

- o disco é nulo ou o tamanho de bloco é 0;
- o tamanho não é múltiplo de 512;
- o disco está montado ou ainda tem descritor aberto;
- o disco é pequeno demais para superbloco, um setor de i-nodes, o mapa e um bloco de dados.

Em caso de sucesso grava superbloco, zera o setor 1, zera o mapa, inicializa todos os i-nodes, cria a raiz e grava o superbloco de novo já com um bloco a menos livre. O valor devolvido é `totalBlocks`.

A formatação não apaga setor por setor a área de dados. Não precisa: bloco só é lido depois de alocado, e a alocação zera o bloco.

### `myFSxMount`

`x = 1` monta. Lê o superbloco, valida, confere a raiz, reconta os blocos livres e passa a aceitar operações naquele `Disk`. Se já existe volume montado, devolve 0. Disco sem MyFS (magia errada) devolve 0, e o simulador mostra falha de montagem.

`x = 0` desmonta. Exige que seja o disco montado e que `myFSIsIdle` seja verdadeiro. Grava o superbloco e esquece o volume. Qualquer outro `x` devolve 0.

Sucesso é um valor positivo (1). Falha é 0. Essa convenção é a do enunciado, diferente do `-1` usado em `open`/`read`/`write`.

### `myFSOpen`

Exige volume montado naquele disco. Resolve o caminho como arquivo, criando o arquivo se o pai existir e o nome ainda não existir. Se o caminho for um diretório, falha. Devolve o descritor (1 a 128) ou -1 se o caminho é inválido, acabaram os i-nodes, acabaram os blocos ou acabaram os descritores.

### `myFSRead` e `myFSWrite`

Operam no descritor de **arquivo**. O número de bytes efetivo pode ser menor que `nbytes` na leitura, quando falta arquivo. Na escrita, ou grava tudo o que foi pedido ou devolve -1 (disco cheio, descritor inválido, estouro de offset). Não há escrita parcial silenciosa: se a alocação de bloco falha antes de gravar, nada é confirmado no tamanho.

### `myFSClose`

Só fecha descritor de arquivo. Se este era o último descritor e o contador de referências já é 0 (o nome foi apagado antes), libera blocos e i-node. Devolve 0, ou -1 se o descritor não é um arquivo aberto.

### `myFSOpenDir`

Igual ao `open`, mas o objeto final é um diretório. Cria o diretório se não existir. `/` abre a raiz e não cria outra. Abrir um arquivo como diretório falha.

### `myFSReadDir`

Lê a próxima entrada viva a partir do cursor do diretório. Copia o nome para `filename` com `\0` no fim (no máximo 255 caracteres mais o terminador) e o número do i-node para `*inumber`.

- devolve 1 quando leu uma entrada;
- devolve 0 no fim;
- devolve -1 se o descritor não é diretório ou se o cursor não está alinhado a uma entrada.

O cursor avança também sobre as vagas, senão uma vaga no meio esconderia o resto do diretório. Para listar de novo é preciso fechar e abrir o diretório: não há como rebobinar.

### `myFSLink`

Acrescenta, no diretório aberto, um nome novo apontando para um i-node de arquivo que já existe. Soma 1 nas referências. Se a inserção falha (nome repetido, disco cheio), a soma é desfeita.

### `myFSUnlink`

Remove o nome do diretório aberto. Aplica as regras de diretório não vazio, diretório aberto e raiz descritas acima. No arquivo, decrementa a referência e libera o i-node se ela chegou a zero e não há descritor aberto.

### `myFSCloseDir`

Fecha descritor de diretório. Fechar um arquivo com esta função devolve -1, e o contrário também.

## O que cada campo do i-node significa no MyFS

| Campo da API | Uso |
|---|---|
| endereços de bloco | LBA do primeiro setor de cada bloco, em ordem |
| `next` | i-node de extensão, gerido por `inodeAddBlock` |
| tipo | 64 arquivo, 128 diretório |
| tamanho | bytes visíveis; diretório inclui vagas |
| dono | 0 (não usado) |
| grupo | i-node do pai; na raiz, 1 |
| permissão | `0777` gravado, não verificado |
| referências | quantidade de nomes; 0 com arquivo ainda aberto significa “apagar no último close” |

## Como compilar e usar o simulador

Na pasta do trabalho:

```bash
gcc -std=c11 -Wall -Wextra -o myfs main.c myfs.c vfs.c inode.c disk.c util.c
./myfs
```

Os avisos que aparecem vêm de `inode.c`, `util.c` e `main.c`, que não podem ser modificados. `myfs.c` compila sem aviso.

Um roteiro curto, com as teclas do menu:

1. **D**isco → **B**uild. Nome, por exemplo `disco.dsk`. Cilindros: 8 já chegam para testar. Disco grande fica lento porque cada troca de cilindro dorme 10 ms dentro de `disk.c`.
2. **C**onnect no mesmo arquivo.
3. **F**ilesystem → **F**ormat. Disk ID `0`, Filesystem ID **`1`**, block size em setores: `1` (512 bytes), `2` (1024) ou `4` (2048). `0` cancela.
4. **M**ount root. Disk ID `0`, Filesystem ID **`1`**.
5. Arquivo na raiz: **I** (file operations) → **O**pen, caminho `/hello`.
6. **W**rite pede só a quantidade de bytes. O simulador **não lê o texto digitado**: ele repete o próprio caminho. Escrever 11 bytes em `/hello` grava `"/hello/hell"`.
7. O cursor ficou no fim. **C**lose e **O**pen de novo, depois **R**ead, para ver o conteúdo desde o início.
8. Diretório: **R** (directory) → **O**pen `/home`. Isso cria `home`. De novo, **O**pen `/home/moreno`. Só então **I** → **O**pen `/home/moreno/doc1`.
9. **L**ist no descritor do diretório mostra `Inode #` e o nome. Esse número é o que o **A**dd entry (`link`) pede.
10. **U**mount só funciona com todos os descritores fechados. **S**how file descriptors lista o que ainda está aberto.
11. Sair com **Q** fecha o que estiver aberto, desmonta e desconecta.

Depois de desmontar e montar de novo, os arquivos continuam lá. O teste de persistência fez exatamente isso com um arquivo de 2500 bytes.

## Testes executados

Foi executado um programa de teste ligado à mesma API do simulador (`installMyFS`, `vfsFormat`, `vfsMountRoot`, `vfsOpen`, `vfsRead`, `vfsWrite`, `vfsClose`, `vfsOpendir`, `vfsReaddir`, `vfsLink`, `vfsUnlink`, `vfsClosedir`, `vfsUnmountRoot`). O programa não faz parte da entrega: `main.c` já define `main`, e um segundo `main` quebraria `gcc *.c`. Todos os casos abaixo passaram num disco de 8 cilindros.

Formatação e montagem:

- bloco de 1000 bytes é recusado;
- montar antes de formatar é recusado;
- formato com bloco de 1024 devolve 222 blocos de dados;
- segunda montagem falha;
- formato com bloco de 512, depois de desmontar, devolve 445 blocos.

Arquivo:

- criar `/hello`, escrever 11 bytes, ler no mesmo descritor devolve 0;
- fechar, abrir e ler devolve `hello world`;
- reescrever `XY` não trunca o resto;
- 300 bytes com todos os valores de `0x00` a `0xFF` voltam iguais;
- leituras parciais respeitam o cursor;
- arquivo de 2500 bytes atravessa vários blocos de 1024, com o primeiro e o último byte conferidos;
- o mesmo arquivo continua íntegro depois de desmontar e montar;
- desmontar com descritor aberto falha; depois do `close`, a desmontagem funciona.

Diretório e caminho:

- `open("/")` falha e `opendir("/")` numa raiz nova não lista nada;
- `opendir` cria `/home` e `/home/moreno`;
- `open("/home")` falha porque é diretório;
- `/home/moreno/doc1` é criado, escrito e lido;
- `/home/moreno/../moreno/doc1` acha o mesmo arquivo;
- `readdir` de `/home` devolve `moreno` e o i-node;
- a raiz lista os nomes criados;
- `open("/nao/existe")` falha;
- nome de 255 caracteres funciona; nome de 256 falha;
- `read` e `close` num diretório falham; `closedir` num arquivo falha.

Links e remoção:

- hard link `alias` lê o mesmo conteúdo de `hello`;
- link repetido com o mesmo nome falha;
- apagar `alias` deixa `hello`; apagar `hello` tira o nome da listagem;
- apagar nome inexistente falha;
- apagar `/home` enquanto `moreno` existe falha;
- apagar o arquivo, depois o subdiretório, depois `home`, funciona;
- 20 arquivos no mesmo diretório são listados;
- apagar um no meio e criar outro reaproveita a vaga, e o nome velho não volta;
- arquivo de 9 blocos de 512 bytes (passa da 8ª entrada do i-node e usa extensão) é lido de volta igual;
- unlink desse arquivo com o descritor ainda aberto permite continuar a leitura; o `close` posterior libera o i-node e a desmontagem sucede.

## Decisões de projeto

**Por que o endereço do bloco é um setor, e não um índice.** `diskReadSector` recebe LBA. Guardar o primeiro setor evita uma conversão a cada leitura e torna o 0 um sentinela seguro.

**Por que um bloco mínimo por i-node.** É uma consequência direta de `inodeFindFreeInode` e de `inodeAddBlock`. Sem isso, a raiz vazia seria o primeiro “i-node livre” e o próximo arquivo a destruiria.

**Por que o pai fica no campo de grupo.** A API não deixa acrescentar campo ao `Inode`, e o enunciado não pede dono nem permissão de verdade. Guardar o pai no próprio i-node permite `..` sem gravar entradas especiais e sem uma tabela extra na memória que se perderia na desmontagem.

**Por que a entrada de diretório é fixa.** Entrada de tamanho variável complica a vaga deixada pelo `unlink`. 260 bytes desperdiçam espaço em nomes curtos e são simples de indexar: a posição `i` está no offset `i * 260`. Com bloco de 512 bytes cabem uma entrada e sobra; com bloco de 1024 cabem três.

**Por que não se trunca ao abrir.** O enunciado diz “criando o arquivo se não existir”. Arquivo que já existe é aberto no modo de leitura e escrita, com cursor no início. Encolher só aconteceria se existisse uma operação de truncar.

**Por que o mapa é atualizado na hora e o contador é recontado na montagem.** Um bit errado perde ou vaza bloco para sempre. Recontar na montagem corrige o campo `freeBlocks` mesmo que o processo anterior tenha caído depois de atualizar o mapa e antes de regravar o superbloco. Dados de arquivo e entradas de diretório também são escritos no setor antes de a função retornar; não há cache sujo de conteúdo esperando a desmontagem. A desmontagem existe para gravar o superbloco e para garantir que não há descritor pendurado.

**Proporção da área de i-nodes.** Um oitavo dos setores é um meio-termo: i-node demais rouba bloco de dados, i-node de menos impede criar arquivo mesmo com disco sobrando (cada arquivo gasta um i-node, e cada grupo de blocos além de 8 gasta outro). O número encolhe sozinho se o bloco pedido for grande demais para o disco.

## Limitações

- Não há `lseek`, truncamento, renomeação nem permissão de acesso. Nada disso aparece na API.
- `.` e `..` funcionam no caminho, mas não aparecem no `readdir`.
- Não há link para diretório. Diretório com conteúdo não é apagado.
- A tabela do diretório não é compactada; só reaproveita vagas.
- Abrir não cria os diretórios do meio do caminho.
- Com a tabela de i-nodes cheia, a busca de extensão feita pela base pode ler a área de dados. Isso é limite de `inodeFindFreeInode`, que não conhece o fim da área de i-nodes.
- Arquivos com extensão de i-node fazem `inodeGetBlockAddr` vazar a memória da extensão. Também é da base.
- Não há jornal de recuperação. O bloco é zerado e só depois marcado como ocupado, então uma interrupção no meio pode perder um bloco (ele continua livre e zerado) sem entregar lixo como se fosse arquivo. A gravação em si é por setor, que é a unidade já garantida por `diskWriteSector`.
- O simulador só monta uma raiz. O MyFS recusa uma segunda montagem enquanto a primeira não sair.

## Arquivos

| Arquivo | Situação |
|---|---|
| `myfs.c` | implementado |
| `myfs.h` | intocado; só declara `installMyFS`, como veio |
| `main.c`, `vfs.c`, `vfs.h`, `inode.c`, `inode.h`, `disk.c`, `disk.h`, `util.c`, `util.h` | intocados |
| `RELATORIO.md` | este relatório |
