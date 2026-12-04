/*
*  myfs.c - Implementacao do sistema de arquivos MyFS
*
*  Autores: SUPER_PROGRAMADORES_C
*  Projeto: Trabalho Pratico II - Sistemas Operacionais
*  Organizacao: Universidade Federal de Juiz de Fora
*  Departamento: Dep. Ciencia da Computacao
*
*  O desenvolvimento deste trabalho esta contido neste arquivo.
*  O layout em disco, o superbloco, o mapa de blocos livres, os
*  diretorios e os descritores de arquivo sao definidos abaixo.
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "myfs.h"
#include "vfs.h"
#include "inode.h"
#include "util.h"

#define MYFS_MAGIC 0x4D594653u /* 'MYFS' */
#define MYFS_FSID 1
#define MYFS_ROOT_INUMBER 1u

/* Entrada de diretorio: inumber (0 = vaga) seguido do nome terminado em \0. */
#define MYFS_ENTRY_SIZE ((unsigned int)(sizeof(unsigned int) + MAX_FILENAME_LENGTH + 1))

/*
 * Superbloco persistido no setor 0.
 * O setor 1 fica reservado: a area de i-nodes, imposta pela API,
 * comeca no setor 2 (inodeAreaBeginSector).
 */
#define SB_MAGIC 0
#define SB_BLOCK_SIZE 1
#define SB_SECTORS_PER_BLOCK 2
#define SB_TOTAL_SECTORS 3
#define SB_INODE_SECTORS 4
#define SB_TOTAL_INODES 5
#define SB_BITMAP_START 6
#define SB_BITMAP_SECTORS 7
#define SB_DATA_START 8
#define SB_TOTAL_BLOCKS 9
#define SB_FREE_BLOCKS 10
#define SB_ROOT_INODE 11
#define SB_NFIELDS 12

typedef struct superblock {
	unsigned int magic;
	unsigned int blockSize;
	unsigned int sectorsPerBlock;
	unsigned int totalSectors;
	unsigned int inodeSectors;
	unsigned int totalInodes;
	unsigned int bitmapStart;
	unsigned int bitmapSectors;
	unsigned int dataStart;
	unsigned int totalBlocks;
	unsigned int freeBlocks;
	unsigned int rootInumber;
} Superblock;

typedef struct open_file {
	int used;
	unsigned int type;
	unsigned int inumber;
	unsigned int cursor;
	Disk *disk;
} OpenFile;

static Superblock sb;
static int fsMounted = 0;
static Disk *fsDisk = NULL;
static OpenFile opens[MAX_FDS];
static int fsRegistered = 0;
static unsigned int inodeHint = 1;

static unsigned int extSlots(void);
static int saveSuperblock(Disk *d);
static int loadSuperblock(Disk *d, Superblock *out);
static int bitmapSet(Disk *d, unsigned int index, int used);
static unsigned int allocBlock(Disk *d);
static int freeBlock(Disk *d, unsigned int sectorAddr);
static unsigned int allocInode(Disk *d);
static int chainReaches(Disk *d, Inode *i, unsigned int blockNum);
static unsigned int blockAddress(Disk *d, Inode *i, unsigned int blockNum);
static unsigned int countAllocatedBlocks(Disk *d, Inode *i);
static int ensureBlocks(Disk *d, Inode *i, unsigned int sizeNeeded);
static int ioBytes(Disk *d, Inode *i, unsigned int offset, char *buf,
                   unsigned int nbytes, int writing);
static int releaseInode(Disk *d, unsigned int inumber);
static int lookupName(Disk *d, unsigned int dirIno, const char *name,
                      unsigned int *child);
static int dirInsert(Disk *d, unsigned int dirIno, const char *name,
                     unsigned int child);
static unsigned int createObject(Disk *d, unsigned int parent,
                                 const char *name, unsigned int type);
static int resolvePath(Disk *d, const char *path, unsigned int finalType,
                       int create, unsigned int *out);
static int openCount(unsigned int inumber);
static OpenFile *fdGet(int fd, unsigned int expectType);
static int allocFd(Disk *d, unsigned int inumber, unsigned int type);
static const char *nextComponent(const char *path, char *name);

/* Quantos enderecos cabem num i-node de extensao.
 * O primeiro i-node guarda  inodeNumBlockAddresses() blocos e, depois,
 * metadados. A implementacao da API usa os demais unsigned int do
 * registro (exceto number e next) quando o i-node e' uma extensao. */
static unsigned int extSlots(void) {
	unsigned int inodeBytes = DISK_SECTORDATASIZE / inodeNumInodesPerSector();
	unsigned int fields = inodeBytes / (unsigned int)sizeof(unsigned int);
	if (fields < 2) return 0;
	return fields - 2;
}

static unsigned int dirEntrySize(void) {
	return MYFS_ENTRY_SIZE;
}

static void packEntry(unsigned char *dst, unsigned int inumber, const char *name) {
	memset(dst, 0, dirEntrySize());
	ul2char(inumber, dst);
	if (name) {
		size_t n = strlen(name);
		if (n > MAX_FILENAME_LENGTH) n = MAX_FILENAME_LENGTH;
		memcpy(dst + sizeof(unsigned int), name, n);
	}
}

static void unpackEntry(const unsigned char *src, unsigned int *inumber, char *name) {
	char2ul((unsigned char *)src, inumber);
	memcpy(name, src + sizeof(unsigned int), MAX_FILENAME_LENGTH + 1);
	name[MAX_FILENAME_LENGTH] = '\0';
}

static int saveSuperblock(Disk *d) {
	unsigned char sector[DISK_SECTORDATASIZE];
	unsigned int fields[SB_NFIELDS];
	unsigned int i;

	memset(sector, 0, sizeof(sector));
	fields[SB_MAGIC] = sb.magic;
	fields[SB_BLOCK_SIZE] = sb.blockSize;
	fields[SB_SECTORS_PER_BLOCK] = sb.sectorsPerBlock;
	fields[SB_TOTAL_SECTORS] = sb.totalSectors;
	fields[SB_INODE_SECTORS] = sb.inodeSectors;
	fields[SB_TOTAL_INODES] = sb.totalInodes;
	fields[SB_BITMAP_START] = sb.bitmapStart;
	fields[SB_BITMAP_SECTORS] = sb.bitmapSectors;
	fields[SB_DATA_START] = sb.dataStart;
	fields[SB_TOTAL_BLOCKS] = sb.totalBlocks;
	fields[SB_FREE_BLOCKS] = sb.freeBlocks;
	fields[SB_ROOT_INODE] = sb.rootInumber;

	for (i = 0; i < SB_NFIELDS; i++)
		ul2char(fields[i], sector + i * sizeof(unsigned int));

	return diskWriteSector(d, 0, sector) < 0 ? -1 : 0;
}

static int loadSuperblock(Disk *d, Superblock *out) {
	unsigned char sector[DISK_SECTORDATASIZE];
	unsigned int fields[SB_NFIELDS];
	unsigned int i;

	if (diskReadSector(d, 0, sector) < 0) return -1;
	for (i = 0; i < SB_NFIELDS; i++)
		char2ul(sector + i * sizeof(unsigned int), &fields[i]);

	out->magic = fields[SB_MAGIC];
	out->blockSize = fields[SB_BLOCK_SIZE];
	out->sectorsPerBlock = fields[SB_SECTORS_PER_BLOCK];
	out->totalSectors = fields[SB_TOTAL_SECTORS];
	out->inodeSectors = fields[SB_INODE_SECTORS];
	out->totalInodes = fields[SB_TOTAL_INODES];
	out->bitmapStart = fields[SB_BITMAP_START];
	out->bitmapSectors = fields[SB_BITMAP_SECTORS];
	out->dataStart = fields[SB_DATA_START];
	out->totalBlocks = fields[SB_TOTAL_BLOCKS];
	out->freeBlocks = fields[SB_FREE_BLOCKS];
	out->rootInumber = fields[SB_ROOT_INODE];
	return 0;
}

static int superblockSane(Disk *d, const Superblock *s) {
	unsigned long nsec;

	if (!s) return 0;
	if (s->magic != MYFS_MAGIC) return 0;
	if (s->blockSize < DISK_SECTORDATASIZE) return 0;
	if (s->blockSize % DISK_SECTORDATASIZE != 0) return 0;
	if (s->sectorsPerBlock != s->blockSize / DISK_SECTORDATASIZE) return 0;
	if (s->sectorsPerBlock == 0 || s->totalBlocks == 0) return 0;
	if (s->totalInodes == 0 || s->inodeSectors == 0) return 0;
	if (s->rootInumber == 0 || s->rootInumber > s->totalInodes) return 0;
	if (s->bitmapSectors == 0 || s->bitmapStart == 0) return 0;

	nsec = diskGetNumSectors(d);
	if (s->totalSectors == 0 || (unsigned long)s->totalSectors != nsec) return 0;
	if ((unsigned long)s->bitmapStart + s->bitmapSectors > nsec) return 0;
	if ((unsigned long)s->dataStart +
	    (unsigned long)s->totalBlocks * s->sectorsPerBlock > nsec)
		return 0;
	if (s->dataStart < inodeAreaBeginSector() + s->inodeSectors) return 0;
	return 1;
}

/* Bit 1 = bloco ocupado, bit 0 = bloco livre. O bit 0 e' o menos significativo. */
static int bitmapSet(Disk *d, unsigned int index, int used) {
	unsigned char sector[DISK_SECTORDATASIZE];
	unsigned int byteIndex, bit, sectorOff, boff;
	unsigned char mask;

	if (index >= sb.totalBlocks) return -1;
	byteIndex = index / 8;
	bit = index % 8;
	sectorOff = byteIndex / DISK_SECTORDATASIZE;
	boff = byteIndex % DISK_SECTORDATASIZE;
	if (sectorOff >= sb.bitmapSectors) return -1;
	if (diskReadSector(d, sb.bitmapStart + sectorOff, sector) < 0) return -1;

	mask = (unsigned char)(1u << bit);
	if (used) sector[boff] = (unsigned char)(sector[boff] | mask);
	else sector[boff] = (unsigned char)(sector[boff] & (unsigned char)~mask);

	return diskWriteSector(d, sb.bitmapStart + sectorOff, sector) < 0 ? -1 : 0;
}

static int bitmapIsUsed(Disk *d, unsigned int index, int *used) {
	unsigned char sector[DISK_SECTORDATASIZE];
	unsigned int byteIndex, bit, sectorOff, boff;

	if (index >= sb.totalBlocks) return -1;
	byteIndex = index / 8;
	bit = index % 8;
	sectorOff = byteIndex / DISK_SECTORDATASIZE;
	boff = byteIndex % DISK_SECTORDATASIZE;
	if (sectorOff >= sb.bitmapSectors) return -1;
	if (diskReadSector(d, sb.bitmapStart + sectorOff, sector) < 0) return -1;
	*used = (sector[boff] >> bit) & 1;
	return 0;
}

static unsigned int recountFree(Disk *d) {
	unsigned int i, freeCount = 0;
	for (i = 0; i < sb.totalBlocks; i++) {
		int used = 1;
		if (bitmapIsUsed(d, i, &used) < 0) return sb.freeBlocks;
		if (!used) freeCount++;
	}
	return freeCount;
}

/* Endereco retornado e' o LBA do primeiro setor do bloco. 0 indica falha:
 * nenhum bloco de dados comeca no setor 0, ocupado pelo superbloco. */
static unsigned int allocBlock(Disk *d) {
	unsigned char zeros[DISK_SECTORDATASIZE];
	unsigned int i, s;

	memset(zeros, 0, sizeof(zeros));
	for (i = 0; i < sb.totalBlocks; i++) {
		int used = 1;
		unsigned int addr;
		if (bitmapIsUsed(d, i, &used) < 0) return 0;
		if (used) continue;

		addr = sb.dataStart + i * sb.sectorsPerBlock;
		for (s = 0; s < sb.sectorsPerBlock; s++) {
			if (diskWriteSector(d, addr + s, zeros) < 0) return 0;
		}
		if (bitmapSet(d, i, 1) < 0) return 0;
		if (sb.freeBlocks > 0) sb.freeBlocks--;
		return addr;
	}
	return 0;
}

static int freeBlock(Disk *d, unsigned int sectorAddr) {
	unsigned int rel, index;
	int used = 0;

	if (sectorAddr < sb.dataStart || sb.sectorsPerBlock == 0) return -1;
	rel = sectorAddr - sb.dataStart;
	if (rel % sb.sectorsPerBlock != 0) return -1;
	index = rel / sb.sectorsPerBlock;
	if (index >= sb.totalBlocks) return -1;
	if (bitmapIsUsed(d, index, &used) < 0) return -1;
	if (!used) return 0;
	if (bitmapSet(d, index, 0) < 0) return -1;
	sb.freeBlocks++;
	return 0;
}

static int initInodeArea(Disk *d) {
	unsigned int ips = inodeNumInodesPerSector();
	unsigned int inodeBytes = DISK_SECTORDATASIZE / ips;
	unsigned int numberOff = inodeBytes - 2 * (unsigned int)sizeof(unsigned int);
	unsigned int s, k;
	unsigned char sector[DISK_SECTORDATASIZE];

	if (ips == 0 || inodeBytes < 2 * sizeof(unsigned int)) return -1;

	for (s = 0; s < sb.inodeSectors; s++) {
		memset(sector, 0, sizeof(sector));
		for (k = 0; k < ips; k++) {
			unsigned int number = s * ips + k + 1;
			unsigned int offset = k * inodeBytes;
			ul2char(number, sector + offset + numberOff);
		}
		if (diskWriteSector(d, inodeAreaBeginSector() + s, sector) < 0)
			return -1;
	}
	return 0;
}

static int zeroSectors(Disk *d, unsigned int start, unsigned int count) {
	unsigned char sector[DISK_SECTORDATASIZE];
	unsigned int i;
	memset(sector, 0, sizeof(sector));
	for (i = 0; i < count; i++) {
		if (diskWriteSector(d, start + i, sector) < 0) return -1;
	}
	return 0;
}

/* I-node livre: sem bloco, sem tipo e sem referencias. A API trata
 * como livre qualquer i-node cujo primeiro endereco de bloco seja 0,
 * por isso todo arquivo criado recebe ao menos um bloco. */
static unsigned int allocInode(Disk *d) {
	unsigned int start, n, scanned;

	if (sb.totalInodes == 0) return 0;
	if (inodeHint < 1 || inodeHint > sb.totalInodes) inodeHint = 1;

	start = inodeHint;
	for (scanned = 0; scanned < sb.totalInodes; scanned++) {
		Inode *i;
		int freeSlot;
		n = ((start - 1 + scanned) % sb.totalInodes) + 1;
		i = inodeLoad(n, d);
		if (!i) return 0;
		freeSlot = inodeGetBlockAddr(i, 0) == 0 &&
		           inodeGetFileType(i) == 0 &&
		           inodeGetRefCount(i) == 0;
		free(i);
		if (freeSlot) {
			inodeHint = (n % sb.totalInodes) + 1;
			return n;
		}
	}
	return 0;
}

static int chainReaches(Disk *d, Inode *i, unsigned int blockNum) {
	unsigned int direct = inodeNumBlockAddresses();
	unsigned int slots = extSlots();
	unsigned int need, next, e;

	if (blockNum < direct) return 1;
	if (slots == 0) return 0;
	need = (blockNum - direct) / slots;
	next = inodeGetNextNumber(i);
	for (e = 0; e <= need; e++) {
		Inode *ext;
		if (next == 0) return 0;
		ext = inodeLoad(next, d);
		if (!ext) return 0;
		next = inodeGetNextNumber(ext);
		free(ext);
	}
	return 1;
}

static unsigned int blockAddress(Disk *d, Inode *i, unsigned int blockNum) {
	if (!i || !chainReaches(d, i, blockNum)) return 0;
	return inodeGetBlockAddr(i, blockNum);
}

static unsigned int countAllocatedBlocks(Disk *d, Inode *i) {
	unsigned int direct = inodeNumBlockAddresses();
	unsigned int n = 0;
	unsigned int b;

	for (b = 0; b < direct; b++) {
		if (inodeGetBlockAddr(i, b) == 0) return n;
		n++;
	}
	while (n <= sb.totalBlocks + direct) {
		unsigned int addr;
		if (!chainReaches(d, i, n)) break;
		addr = inodeGetBlockAddr(i, n);
		if (addr == 0) break;
		n++;
	}
	return n;
}

static int ensureBlocks(Disk *d, Inode *i, unsigned int sizeNeeded) {
	unsigned int need = 1;
	unsigned int have;

	if (sizeNeeded > 0) {
		need = (sizeNeeded + sb.blockSize - 1) / sb.blockSize;
		if (need < 1) need = 1;
	}
	have = countAllocatedBlocks(d, i);
	while (have < need) {
		unsigned int addr = allocBlock(d);
		if (addr == 0) return -1;
		if (inodeAddBlock(i, addr) != 0) {
			freeBlock(d, addr);
			return -1;
		}
		have++;
	}
	return 0;
}

static int ioBytes(Disk *d, Inode *i, unsigned int offset, char *buf,
                   unsigned int nbytes, int writing) {
	unsigned int done = 0;

	if (nbytes == 0) return 0;
	if (!buf) return -1;
	if (nbytes > 0x7fffffffu) return -1;

	while (done < nbytes) {
		unsigned int pos = offset + done;
		unsigned int blockIndex, blockOff, sec, soff, chunk, addr;
		unsigned char sector[DISK_SECTORDATASIZE];

		if (pos < offset) return -1;
		blockIndex = pos / sb.blockSize;
		blockOff = pos % sb.blockSize;
		addr = blockAddress(d, i, blockIndex);
		if (addr == 0) return -1;

		sec = blockOff / DISK_SECTORDATASIZE;
		soff = blockOff % DISK_SECTORDATASIZE;
		if (sec >= sb.sectorsPerBlock) return -1;
		if (diskReadSector(d, addr + sec, sector) < 0) return -1;

		chunk = DISK_SECTORDATASIZE - soff;
		if (chunk > nbytes - done) chunk = nbytes - done;

		if (writing) {
			memcpy(sector + soff, buf + done, chunk);
			if (diskWriteSector(d, addr + sec, sector) < 0) return -1;
		} else {
			memcpy(buf + done, sector + soff, chunk);
		}
		done += chunk;
	}
	return (int)done;
}

static int writeBytes(Disk *d, Inode *i, unsigned int offset,
                      const char *buf, unsigned int nbytes) {
	unsigned int end, oldSize;
	int n;

	if (nbytes == 0) return 0;
	if (!buf) return -1;
	if (offset > 0xffffffffu - nbytes) return -1;
	end = offset + nbytes;
	oldSize = inodeGetFileSize(i);
	if (ensureBlocks(d, i, end > oldSize ? end : oldSize) < 0) return -1;

	if (offset > oldSize) {
		unsigned int gap = offset - oldSize;
		unsigned int zoff = oldSize;
		unsigned char zeros[DISK_SECTORDATASIZE];
		memset(zeros, 0, sizeof(zeros));
		while (gap > 0) {
			unsigned int chunk = gap > DISK_SECTORDATASIZE ? DISK_SECTORDATASIZE : gap;
			if (ioBytes(d, i, zoff, (char *)zeros, chunk, 1) < 0) return -1;
			zoff += chunk;
			gap -= chunk;
		}
	}

	n = ioBytes(d, i, offset, (char *)buf, nbytes, 1);
	if (n < 0) return -1;
	if (end > inodeGetFileSize(i)) {
		inodeSetFileSize(i, end);
		if (inodeSave(i) < 0) return -1;
	}
	return n;
}

static int readBytes(Disk *d, Inode *i, unsigned int offset,
                     char *buf, unsigned int nbytes) {
	unsigned int size = inodeGetFileSize(i);
	if (nbytes == 0) return 0;
	if (!buf) return -1;
	if (offset >= size) return 0;
	if (offset > 0xffffffffu - nbytes || offset + nbytes > size)
		nbytes = size - offset;
	return ioBytes(d, i, offset, buf, nbytes, 0);
}

static int releaseInode(Disk *d, unsigned int inumber) {
	Inode *i;
	unsigned int n, b;

	if (inumber == sb.rootInumber) return -1;
	i = inodeLoad(inumber, d);
	if (!i) return -1;
	n = countAllocatedBlocks(d, i);
	for (b = 0; b < n; b++) {
		unsigned int addr = blockAddress(d, i, b);
		if (addr) freeBlock(d, addr);
	}
	if (inodeClear(i) != 0) {
		free(i);
		return -1;
	}
	free(i);
	return 0;
}

static int lookupName(Disk *d, unsigned int dirIno, const char *name,
                      unsigned int *child) {
	Inode *dir;
	unsigned int size, es, off;

	dir = inodeLoad(dirIno, d);
	if (!dir) return -1;
	if (inodeGetFileType(dir) != FILETYPE_DIR) {
		free(dir);
		return -1;
	}
	size = inodeGetFileSize(dir);
	es = dirEntrySize();
	for (off = 0; off + es <= size; off += es) {
		unsigned char raw[MYFS_ENTRY_SIZE];
		unsigned int ino;
		char ename[MAX_FILENAME_LENGTH + 1];
		if (ioBytes(d, dir, off, (char *)raw, es, 0) != (int)es) {
			free(dir);
			return -1;
		}
		unpackEntry(raw, &ino, ename);
		if (ino != 0 && strcmp(ename, name) == 0) {
			*child = ino;
			free(dir);
			return 1;
		}
	}
	free(dir);
	return 0;
}

static int dirInsert(Disk *d, unsigned int dirIno, const char *name,
                     unsigned int child) {
	Inode *dir;
	unsigned int size, es, off, hole;
	int haveHole = 0;
	unsigned char raw[MYFS_ENTRY_SIZE];
	int rc;

	if (!name || name[0] == '\0' || strlen(name) > MAX_FILENAME_LENGTH)
		return -1;
	if (strchr(name, '/') != NULL) return -1;
	dir = inodeLoad(dirIno, d);
	if (!dir) return -1;
	if (inodeGetFileType(dir) != FILETYPE_DIR) {
		free(dir);
		return -1;
	}

	size = inodeGetFileSize(dir);
	es = dirEntrySize();
	hole = 0;
	for (off = 0; off + es <= size; off += es) {
		unsigned int ino;
		char ename[MAX_FILENAME_LENGTH + 1];
		if (ioBytes(d, dir, off, (char *)raw, es, 0) != (int)es) {
			free(dir);
			return -1;
		}
		unpackEntry(raw, &ino, ename);
		if (ino == 0 && !haveHole) {
			haveHole = 1;
			hole = off;
		} else if (ino != 0 && strcmp(ename, name) == 0) {
			free(dir);
			return -1;
		}
	}

	packEntry(raw, child, name);
	if (haveHole)
		rc = ioBytes(d, dir, hole, (char *)raw, es, 1) == (int)es ? 0 : -1;
	else
		rc = writeBytes(d, dir, size, (const char *)raw, es) == (int)es ? 0 : -1;

	free(dir);
	return rc;
}

static unsigned int createObject(Disk *d, unsigned int parent,
                                 const char *name, unsigned int type) {
	unsigned int ino, addr;
	Inode *i;

	if (!name || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return 0;
	ino = allocInode(d);
	if (ino == 0) return 0;
	i = inodeLoad(ino, d);
	if (!i) return 0;

	addr = allocBlock(d);
	if (addr == 0) {
		free(i);
		return 0;
	}
	inodeSetFileType(i, type);
	inodeSetFileSize(i, 0);
	inodeSetRefCount(i, 1);
	inodeSetOwner(i, 0);
	inodeSetGroupOwner(i, parent);
	inodeSetPermission(i, 0777);
	if (inodeAddBlock(i, addr) != 0) {
		freeBlock(d, addr);
		free(i);
		return 0;
	}
	free(i);

	if (dirInsert(d, parent, name, ino) != 0) {
		releaseInode(d, ino);
		return 0;
	}
	return ino;
}

static const char *nextComponent(const char *path, char *name) {
	unsigned int n = 0;
	while (*path == '/') path++;
	if (*path == '\0') {
		name[0] = '\0';
		return path;
	}
	while (*path && *path != '/') {
		if (n >= MAX_FILENAME_LENGTH) return NULL;
		name[n++] = *path++;
	}
	name[n] = '\0';
	return path;
}

static int objectType(Disk *d, unsigned int inumber, unsigned int *type) {
	Inode *i = inodeLoad(inumber, d);
	if (!i) return -1;
	*type = inodeGetFileType(i);
	free(i);
	return 0;
}

static int resolvePath(Disk *d, const char *path, unsigned int finalType,
                       int create, unsigned int *out) {
	unsigned int current;
	const char *p;
	char name[MAX_FILENAME_LENGTH + 1];

	if (!path || path[0] == '\0' || !out) return -1;
	current = sb.rootInumber;
	p = path;

	p = nextComponent(p, name);
	if (!p) return -1;
	if (name[0] == '\0') {
		if (finalType == FILETYPE_REGULAR) return -1;
		*out = current;
		return 0;
	}

	for (;;) {
		char upcoming[MAX_FILENAME_LENGTH + 1];
		const char *rest;
		int isLast;
		unsigned int child = 0;
		unsigned int type = 0;
		int found;

		rest = nextComponent(p, upcoming);
		if (!rest) return -1;
		isLast = upcoming[0] == '\0';
		/* Barra no final so faz sentido para diretorio (/docs/). */
		if (isLast && *p == '/' && finalType != FILETYPE_DIR) return -1;

		if (strcmp(name, ".") == 0) {
			if (objectType(d, current, &type) < 0) return -1;
			if (isLast) {
				if (type != finalType) return -1;
				*out = current;
				return 0;
			}
		} else if (strcmp(name, "..") == 0) {
			Inode *cur = inodeLoad(current, d);
			unsigned int parent;
			if (!cur) return -1;
			parent = inodeGetGroupOwner(cur);
			free(cur);
			if (parent == 0 || parent > sb.totalInodes)
				parent = sb.rootInumber;
			current = parent;
			if (isLast) {
				if (objectType(d, current, &type) < 0) return -1;
				if (type != finalType) return -1;
				*out = current;
				return 0;
			}
		} else {
			found = lookupName(d, current, name, &child);
			if (found < 0) return -1;
			if (!found) {
				if (!isLast || !create || finalType == 0) return -1;
				child = createObject(d, current, name, finalType);
				if (child == 0) return -1;
				*out = child;
				return 0;
			}
			if (objectType(d, child, &type) < 0) return -1;
			if (!isLast) {
				if (type != FILETYPE_DIR) return -1;
				current = child;
			} else {
				if (type != finalType) return -1;
				*out = child;
				return 0;
			}
		}

		if (isLast) {
			*out = current;
			return 0;
		}
		memcpy(name, upcoming, sizeof(name));
		p = rest;
	}
}

static int openCount(unsigned int inumber) {
	int i, c = 0;
	for (i = 0; i < MAX_FDS; i++) {
		if (opens[i].used && opens[i].inumber == inumber &&
		    opens[i].disk == fsDisk)
			c++;
	}
	return c;
}

static OpenFile *fdGet(int fd, unsigned int expectType) {
	OpenFile *f;
	if (!fsMounted) return NULL;
	if (fd < 1 || fd > MAX_FDS) return NULL;
	f = &opens[fd - 1];
	if (!f->used || f->disk != fsDisk) return NULL;
	if (expectType && f->type != expectType) return NULL;
	return f;
}

static int allocFd(Disk *d, unsigned int inumber, unsigned int type) {
	int i;
	for (i = 0; i < MAX_FDS; i++) {
		if (!opens[i].used) {
			opens[i].used = 1;
			opens[i].type = type;
			opens[i].inumber = inumber;
			opens[i].cursor = 0;
			opens[i].disk = d;
			return i + 1;
		}
	}
	return -1;
}

static int closeCommon(int fd, unsigned int type) {
	OpenFile *f;
	unsigned int inumber;
	Disk *d;
	Inode *i;
	unsigned int refs;

	f = fdGet(fd, type);
	if (!f) return -1;
	inumber = f->inumber;
	d = f->disk;
	f->used = 0;

	i = inodeLoad(inumber, d);
	if (!i) return 0;
	refs = inodeGetRefCount(i);
	free(i);
	if (refs == 0 && openCount(inumber) == 0)
		releaseInode(d, inumber);
	return 0;
}

static int computeLayout(unsigned int totalSectors, unsigned int blockSize,
                         Superblock *out) {
	unsigned int spb, ips, inodeSectors;

	if (blockSize < DISK_SECTORDATASIZE ||
	    blockSize % DISK_SECTORDATASIZE != 0)
		return -1;
	spb = blockSize / DISK_SECTORDATASIZE;
	ips = inodeNumInodesPerSector();
	if (spb == 0 || ips == 0 || totalSectors < 4) return -1;

	inodeSectors = totalSectors / 8;
	if (inodeSectors < 1) inodeSectors = 1;

	while (1) {
		unsigned int meta = 2 + inodeSectors;
		unsigned int remain;
		unsigned int bitmapSectors;

		if (meta >= totalSectors) {
			if (inodeSectors == 1) return -1;
			inodeSectors--;
			continue;
		}
		remain = totalSectors - meta;
		for (bitmapSectors = 1; bitmapSectors < remain; bitmapSectors++) {
			unsigned int dataSectors = remain - bitmapSectors;
			unsigned int blocks = dataSectors / spb;
			unsigned int needBytes, needSectors;

			if (blocks < 1) break;
			needBytes = (blocks + 7) / 8;
			needSectors = (needBytes + DISK_SECTORDATASIZE - 1) / DISK_SECTORDATASIZE;
			if (needSectors <= bitmapSectors) {
				bitmapSectors = needSectors;
				dataSectors = remain - bitmapSectors;
				blocks = dataSectors / spb;
				if (blocks < 1) break;
				needBytes = (blocks + 7) / 8;
				needSectors = (needBytes + DISK_SECTORDATASIZE - 1) / DISK_SECTORDATASIZE;
				if (needSectors > bitmapSectors) break;

				memset(out, 0, sizeof(*out));
				out->magic = MYFS_MAGIC;
				out->blockSize = blockSize;
				out->sectorsPerBlock = spb;
				out->totalSectors = totalSectors;
				out->inodeSectors = inodeSectors;
				out->totalInodes = inodeSectors * ips;
				out->bitmapStart = 2 + inodeSectors;
				out->bitmapSectors = bitmapSectors;
				out->dataStart = out->bitmapStart + bitmapSectors;
				out->totalBlocks = blocks;
				out->freeBlocks = blocks;
				out->rootInumber = MYFS_ROOT_INUMBER;
				return 0;
			}
		}
		if (inodeSectors == 1) return -1;
		inodeSectors--;
	}
}

static int createRoot(Disk *d) {
	Inode *i;
	unsigned int addr;

	i = inodeLoad(MYFS_ROOT_INUMBER, d);
	if (!i) return -1;
	addr = allocBlock(d);
	if (addr == 0) {
		free(i);
		return -1;
	}
	inodeSetFileType(i, FILETYPE_DIR);
	inodeSetFileSize(i, 0);
	inodeSetRefCount(i, 1);
	inodeSetOwner(i, 0);
	inodeSetGroupOwner(i, MYFS_ROOT_INUMBER);
	inodeSetPermission(i, 0777);
	if (inodeAddBlock(i, addr) != 0) {
		freeBlock(d, addr);
		free(i);
		return -1;
	}
	free(i);
	sb.rootInumber = MYFS_ROOT_INUMBER;
	inodeHint = 2;
	return 0;
}

int myFSIsIdle (Disk *d) {
	int i;
	if (!d) return 0;
	for (i = 0; i < MAX_FDS; i++) {
		if (opens[i].used && opens[i].disk == d) return 0;
	}
	return 1;
}

int myFSFormat (Disk *d, unsigned int blockSize) {
	unsigned long nsec;
	int i;

	if (!d || blockSize == 0) return -1;
	if (fsMounted && fsDisk == d) return -1;
	for (i = 0; i < MAX_FDS; i++) {
		if (opens[i].used && opens[i].disk == d) return -1;
	}

	nsec = diskGetNumSectors(d);
	if (nsec == 0 || nsec > 0xfffffffful) return -1;
	if (computeLayout((unsigned int)nsec, blockSize, &sb) < 0) return -1;

	if (saveSuperblock(d) < 0) return -1;
	if (zeroSectors(d, 1, 1) < 0) return -1;
	if (zeroSectors(d, sb.bitmapStart, sb.bitmapSectors) < 0) return -1;
	if (initInodeArea(d) < 0) return -1;
	if (createRoot(d) < 0) return -1;
	if (saveSuperblock(d) < 0) return -1;

	if (sb.totalBlocks > 0x7fffffffu) return -1;
	return (int)sb.totalBlocks;
}

int myFSxMount (Disk *d, int x) {
	Superblock loaded;
	Inode *root;
	unsigned int freeCount;

	if (!d) return 0;

	if (x == 1) {
		if (fsMounted) return 0;
		if (loadSuperblock(d, &loaded) < 0) return 0;
		if (!superblockSane(d, &loaded)) return 0;
		sb = loaded;
		root = inodeLoad(sb.rootInumber, d);
		if (!root) return 0;
		if (inodeGetFileType(root) != FILETYPE_DIR ||
		    inodeGetBlockAddr(root, 0) == 0) {
			free(root);
			return 0;
		}
		free(root);
		freeCount = recountFree(d);
		sb.freeBlocks = freeCount;
		fsDisk = d;
		fsMounted = 1;
		inodeHint = 1;
		if (saveSuperblock(d) < 0) {
			fsMounted = 0;
			fsDisk = NULL;
			return 0;
		}
		return 1;
	}

	if (x == 0) {
		if (!fsMounted || fsDisk != d) return 0;
		if (!myFSIsIdle(d)) return 0;
		if (saveSuperblock(d) < 0) return 0;
		fsMounted = 0;
		fsDisk = NULL;
		return 1;
	}
	return 0;
}

int myFSOpen (Disk *d, const char *path) {
	unsigned int ino;
	if (!fsMounted || d != fsDisk || !path) return -1;
	if (resolvePath(d, path, FILETYPE_REGULAR, 1, &ino) != 0) return -1;
	return allocFd(d, ino, FILETYPE_REGULAR);
}

int myFSRead (int fd, char *buf, unsigned int nbytes) {
	OpenFile *f;
	Inode *i;
	int n;

	f = fdGet(fd, FILETYPE_REGULAR);
	if (!f) return -1;
	if (nbytes == 0) return 0;
	if (!buf) return -1;
	i = inodeLoad(f->inumber, f->disk);
	if (!i) return -1;
	n = readBytes(f->disk, i, f->cursor, buf, nbytes);
	free(i);
	if (n < 0) return -1;
	f->cursor += (unsigned int)n;
	return n;
}

int myFSWrite (int fd, const char *buf, unsigned int nbytes) {
	OpenFile *f;
	Inode *i;
	int n;

	f = fdGet(fd, FILETYPE_REGULAR);
	if (!f) return -1;
	if (nbytes == 0) return 0;
	if (!buf) return -1;
	i = inodeLoad(f->inumber, f->disk);
	if (!i) return -1;
	n = writeBytes(f->disk, i, f->cursor, buf, nbytes);
	free(i);
	if (n < 0) return -1;
	f->cursor += (unsigned int)n;
	return n;
}

int myFSClose (int fd) {
	return closeCommon(fd, FILETYPE_REGULAR);
}

/*
 * Funcoes riscadas em vermelho no enunciado. Nao fazem parte da entrega.
 * O corpo original fica comentado. As versoes ativas, logo abaixo, so
 * devolvem erro: o VFS exige os ponteiros na hora de registrar o MyFS.
 *
 * dirRemove, dirIsEmpty e dropRefAndMaybeFree so eram usadas por unlink.
 *
static int dirRemove(Disk *d, unsigned int dirIno, const char *name,
                     unsigned int *child) {
	Inode *dir;
	unsigned int size, es, off;

	dir = inodeLoad(dirIno, d);
	if (!dir) return -1;
	if (inodeGetFileType(dir) != FILETYPE_DIR) {
		free(dir);
		return -1;
	}
	size = inodeGetFileSize(dir);
	es = dirEntrySize();
	for (off = 0; off + es <= size; off += es) {
		unsigned char raw[MYFS_ENTRY_SIZE];
		unsigned int ino;
		char ename[MAX_FILENAME_LENGTH + 1];
		if (ioBytes(d, dir, off, (char *)raw, es, 0) != (int)es) {
			free(dir);
			return -1;
		}
		unpackEntry(raw, &ino, ename);
		if (ino != 0 && strcmp(ename, name) == 0) {
			packEntry(raw, 0, "");
			if (ioBytes(d, dir, off, (char *)raw, es, 1) != (int)es) {
				free(dir);
				return -1;
			}
			*child = ino;
			free(dir);
			return 0;
		}
	}
	free(dir);
	return -1;
}

static int dirIsEmpty(Disk *d, Inode *dir) {
	unsigned int size = inodeGetFileSize(dir);
	unsigned int es = dirEntrySize();
	unsigned int off;

	for (off = 0; off + es <= size; off += es) {
		unsigned char raw[MYFS_ENTRY_SIZE];
		unsigned int ino;
		char ename[MAX_FILENAME_LENGTH + 1];
		if (ioBytes(d, dir, off, (char *)raw, es, 0) != (int)es) return -1;
		unpackEntry(raw, &ino, ename);
		if (ino != 0) return 0;
	}
	return 1;
}

static int dropRefAndMaybeFree(Disk *d, unsigned int inumber) {
	Inode *i;
	unsigned int refs;

	i = inodeLoad(inumber, d);
	if (!i) return -1;
	refs = inodeGetRefCount(i);
	if (refs > 0) refs--;
	inodeSetRefCount(i, refs);
	if (inodeSave(i) < 0) {
		free(i);
		return -1;
	}
	free(i);
	if (refs == 0 && openCount(inumber) == 0)
		return releaseInode(d, inumber);
	return 0;
}

int myFSOpenDir (Disk *d, const char *path) {
	unsigned int ino;
	if (!fsMounted || d != fsDisk || !path) return -1;
	if (resolvePath(d, path, FILETYPE_DIR, 1, &ino) != 0) return -1;
	return allocFd(d, ino, FILETYPE_DIR);
}

int myFSReadDir (int fd, char *filename, unsigned int *inumber) {
	OpenFile *f;
	Inode *dir;
	unsigned int size, es;

	f = fdGet(fd, FILETYPE_DIR);
	if (!f || !filename || !inumber) return -1;
	dir = inodeLoad(f->inumber, f->disk);
	if (!dir) return -1;
	size = inodeGetFileSize(dir);
	es = dirEntrySize();
	if (es == 0 || (f->cursor % es) != 0) {
		free(dir);
		return -1;
	}

	while (f->cursor + es <= size) {
		unsigned char raw[MYFS_ENTRY_SIZE];
		unsigned int ino;
		char ename[MAX_FILENAME_LENGTH + 1];
		unsigned int at = f->cursor;
		f->cursor += es;
		if (ioBytes(f->disk, dir, at, (char *)raw, es, 0) != (int)es) {
			free(dir);
			return -1;
		}
		unpackEntry(raw, &ino, ename);
		if (ino == 0) continue;
		memcpy(filename, ename, MAX_FILENAME_LENGTH + 1);
		filename[MAX_FILENAME_LENGTH] = '\0';
		*inumber = ino;
		free(dir);
		return 1;
	}
	free(dir);
	return 0;
}

int myFSLink (int fd, const char *filename, unsigned int inumber) {
	OpenFile *f;
	Inode *target;
	unsigned int type, refs;

	f = fdGet(fd, FILETYPE_DIR);
	if (!f || !filename || filename[0] == '\0') return -1;
	if (strlen(filename) > MAX_FILENAME_LENGTH) return -1;
	if (strcmp(filename, ".") == 0 || strcmp(filename, "..") == 0) return -1;
	if (inumber < 1 || inumber > sb.totalInodes) return -1;

	target = inodeLoad(inumber, f->disk);
	if (!target) return -1;
	type = inodeGetFileType(target);
	if (type != FILETYPE_REGULAR || inodeGetBlockAddr(target, 0) == 0) {
		free(target);
		return -1;
	}
	refs = inodeGetRefCount(target) + 1;
	inodeSetRefCount(target, refs);
	if (inodeSave(target) < 0) {
		free(target);
		return -1;
	}
	if (dirInsert(f->disk, f->inumber, filename, inumber) != 0) {
		inodeSetRefCount(target, refs - 1);
		inodeSave(target);
		free(target);
		return -1;
	}
	free(target);
	return 0;
}

int myFSUnlink (int fd, const char *filename) {
	OpenFile *f;
	unsigned int child = 0;
	Inode *target;
	unsigned int type;
	int empty;

	f = fdGet(fd, FILETYPE_DIR);
	if (!f || !filename || filename[0] == '\0') return -1;
	if (strcmp(filename, ".") == 0 || strcmp(filename, "..") == 0) return -1;
	if (dirRemove(f->disk, f->inumber, filename, &child) != 0) return -1;

	target = inodeLoad(child, f->disk);
	if (!target || child == sb.rootInumber) {
		dirInsert(f->disk, f->inumber, filename, child);
		if (target) free(target);
		return -1;
	}
	type = inodeGetFileType(target);
	if (type == FILETYPE_DIR) {
		if (openCount(child) > 0) {
			dirInsert(f->disk, f->inumber, filename, child);
			free(target);
			return -1;
		}
		empty = dirIsEmpty(f->disk, target);
		if (empty != 1) {
			dirInsert(f->disk, f->inumber, filename, child);
			free(target);
			return -1;
		}
	}
	free(target);
	return dropRefAndMaybeFree(f->disk, child);
}

int myFSCloseDir (int fd) {
	return closeCommon(fd, FILETYPE_DIR);
}
*/

int myFSOpenDir (Disk *d, const char *path) {
	(void)d;
	(void)path;
	return -1;
}

int myFSReadDir (int fd, char *filename, unsigned int *inumber) {
	(void)fd;
	(void)filename;
	(void)inumber;
	return -1;
}

int myFSLink (int fd, const char *filename, unsigned int inumber) {
	(void)fd;
	(void)filename;
	(void)inumber;
	return -1;
}

int myFSUnlink (int fd, const char *filename) {
	(void)fd;
	(void)filename;
	return -1;
}

int myFSCloseDir (int fd) {
	(void)fd;
	return -1;
}

static FSInfo myfsInfo = {
	MYFS_FSID,
	"MyFS",
	myFSIsIdle,
	myFSFormat,
	myFSxMount,
	myFSOpen,
	myFSRead,
	myFSWrite,
	myFSClose,
	myFSOpenDir,
	myFSReadDir,
	myFSLink,
	myFSUnlink,
	myFSCloseDir
};

int installMyFS (void) {
	int slot;
	if (fsRegistered) return 0;
	memset(opens, 0, sizeof(opens));
	slot = vfsRegisterFS(&myfsInfo);
	if (slot < 0) return -1;
	fsRegistered = 1;
	return slot;
}
