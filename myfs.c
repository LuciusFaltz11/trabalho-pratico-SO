/*
*  myfs.c - Implementacao do sistema de arquivos MyFS
*
*  Autores: Lucius Faltz Lassarote da Silva e Yan Vieira Guimarães 
*  Projeto: Trabalho Prático - Sistemas Operacionais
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
	unsigned int magicNumber;
	unsigned int blockSizeBytes;
	unsigned int sectorsPerBlock;
	unsigned int totalSectors;
	unsigned int inodeSectorCount;
	unsigned int totalInodes;
	unsigned int bitmapStartSector;
	unsigned int bitmapSectorCount;
	unsigned int dataStartSector;
	unsigned int totalDataBlocks;
	unsigned int freeDataBlocks;
	unsigned int rootInodeNumber;
} Superblock;

typedef struct open_file {
	int isOpen;
	unsigned int fileType;
	unsigned int inodeNumber;
	unsigned int currentOffset;
	Disk *disk;
} OpenFile;

static Superblock volumeSuperblock;
static int isFileSystemMounted = 0;
static Disk *mountedDisk = NULL;
static OpenFile openFiles[MAX_FDS];
static int isFileSystemRegistered = 0;
static unsigned int nextFreeInodeHint = 1;

static unsigned int extSlots(void);
static int saveSuperblock(Disk *disk);
static int loadSuperblock(Disk *disk, Superblock *destination);
static int bitmapSet(Disk *disk, unsigned int blockIndex, int isOccupied);
static unsigned int allocBlock(Disk *disk);
static int freeBlock(Disk *disk, unsigned int firstSectorAddress);
static unsigned int allocInode(Disk *disk);
static int chainReaches(Disk *disk, Inode *inode, unsigned int blockIndex);
static unsigned int blockAddress(Disk *disk, Inode *inode, unsigned int blockIndex);
static unsigned int countAllocatedBlocks(Disk *disk, Inode *inode);
static int ensureBlocks(Disk *disk, Inode *inode, unsigned int sizeNeededBytes);
static int ioBytes(Disk *disk, Inode *inode, unsigned int byteOffset, char *buffer,
                   unsigned int byteCount, int isWriting);
static int releaseInode(Disk *disk, unsigned int inodeNumber);
static int lookupName(Disk *disk, unsigned int directoryInodeNumber, const char *entryName,
                      unsigned int *childInodeNumber);
static int dirInsert(Disk *disk, unsigned int directoryInodeNumber, const char *entryName,
                     unsigned int childInodeNumber);
static unsigned int createObject(Disk *disk, unsigned int parentInodeNumber,
                                 const char *entryName, unsigned int fileType);
static int resolvePath(Disk *disk, const char *path, unsigned int expectedFileType,
                       int createIfMissing, unsigned int *resolvedInodeNumber);
static int openCount(unsigned int inodeNumber);
static OpenFile *fdGet(int fileDescriptor, unsigned int expectedFileType);
static int allocFd(Disk *disk, unsigned int inodeNumber, unsigned int fileType);
static const char *nextComponent(const char *path, char *componentName);

/* Quantos enderecos cabem num i-node de extensao.
 * O primeiro i-node guarda  inodeNumBlockAddresses() blocos e, depois,
 * metadados. A implementacao da API usa os demais unsigned int do
 * registro (exceto number e next) quando o i-node e' uma extensao. */
static unsigned int extSlots(void) {
	unsigned int bytesPerInode = DISK_SECTORDATASIZE / inodeNumInodesPerSector();
	unsigned int unsignedIntCount = bytesPerInode / (unsigned int)sizeof(unsigned int);
	if (unsignedIntCount < 2) return 0;
	return unsignedIntCount - 2;
}

static unsigned int dirEntrySize(void) {
	return MYFS_ENTRY_SIZE;
}

static void packEntry(unsigned char *destination, unsigned int inodeNumber, const char *entryName) {
	memset(destination, 0, dirEntrySize());
	ul2char(inodeNumber, destination);
	if (entryName) {
		size_t nameLength = strlen(entryName);
		if (nameLength > MAX_FILENAME_LENGTH) nameLength = MAX_FILENAME_LENGTH;
		memcpy(destination + sizeof(unsigned int), entryName, nameLength);
	}
}

static void unpackEntry(const unsigned char *source, unsigned int *inodeNumber, char *entryName) {
	char2ul((unsigned char *)source, inodeNumber);
	memcpy(entryName, source + sizeof(unsigned int), MAX_FILENAME_LENGTH + 1);
	entryName[MAX_FILENAME_LENGTH] = '\0';
}

static int saveSuperblock(Disk *disk) {
	unsigned char sectorBuffer[DISK_SECTORDATASIZE];
	unsigned int superblockFields[SB_NFIELDS];
	unsigned int fieldIndex;

	memset(sectorBuffer, 0, sizeof(sectorBuffer));
	superblockFields[SB_MAGIC] = volumeSuperblock.magicNumber;
	superblockFields[SB_BLOCK_SIZE] = volumeSuperblock.blockSizeBytes;
	superblockFields[SB_SECTORS_PER_BLOCK] = volumeSuperblock.sectorsPerBlock;
	superblockFields[SB_TOTAL_SECTORS] = volumeSuperblock.totalSectors;
	superblockFields[SB_INODE_SECTORS] = volumeSuperblock.inodeSectorCount;
	superblockFields[SB_TOTAL_INODES] = volumeSuperblock.totalInodes;
	superblockFields[SB_BITMAP_START] = volumeSuperblock.bitmapStartSector;
	superblockFields[SB_BITMAP_SECTORS] = volumeSuperblock.bitmapSectorCount;
	superblockFields[SB_DATA_START] = volumeSuperblock.dataStartSector;
	superblockFields[SB_TOTAL_BLOCKS] = volumeSuperblock.totalDataBlocks;
	superblockFields[SB_FREE_BLOCKS] = volumeSuperblock.freeDataBlocks;
	superblockFields[SB_ROOT_INODE] = volumeSuperblock.rootInodeNumber;

	for (fieldIndex = 0; fieldIndex < SB_NFIELDS; fieldIndex++)
		ul2char(superblockFields[fieldIndex],
		        sectorBuffer + fieldIndex * sizeof(unsigned int));

	return diskWriteSector(disk, 0, sectorBuffer) < 0 ? -1 : 0;
}

static int loadSuperblock(Disk *disk, Superblock *destination) {
	unsigned char sectorBuffer[DISK_SECTORDATASIZE];
	unsigned int superblockFields[SB_NFIELDS];
	unsigned int fieldIndex;

	if (diskReadSector(disk, 0, sectorBuffer) < 0) return -1;
	for (fieldIndex = 0; fieldIndex < SB_NFIELDS; fieldIndex++)
		char2ul(sectorBuffer + fieldIndex * sizeof(unsigned int),
		        &superblockFields[fieldIndex]);

	destination->magicNumber = superblockFields[SB_MAGIC];
	destination->blockSizeBytes = superblockFields[SB_BLOCK_SIZE];
	destination->sectorsPerBlock = superblockFields[SB_SECTORS_PER_BLOCK];
	destination->totalSectors = superblockFields[SB_TOTAL_SECTORS];
	destination->inodeSectorCount = superblockFields[SB_INODE_SECTORS];
	destination->totalInodes = superblockFields[SB_TOTAL_INODES];
	destination->bitmapStartSector = superblockFields[SB_BITMAP_START];
	destination->bitmapSectorCount = superblockFields[SB_BITMAP_SECTORS];
	destination->dataStartSector = superblockFields[SB_DATA_START];
	destination->totalDataBlocks = superblockFields[SB_TOTAL_BLOCKS];
	destination->freeDataBlocks = superblockFields[SB_FREE_BLOCKS];
	destination->rootInodeNumber = superblockFields[SB_ROOT_INODE];
	return 0;
}

static int superblockSane(Disk *disk, const Superblock *superblock) {
	unsigned long sectorCountOnDisk;

	if (!superblock) return 0;
	if (superblock->magicNumber != MYFS_MAGIC) return 0;
	if (superblock->blockSizeBytes < DISK_SECTORDATASIZE) return 0;
	if (superblock->blockSizeBytes % DISK_SECTORDATASIZE != 0) return 0;
	if (superblock->sectorsPerBlock != superblock->blockSizeBytes / DISK_SECTORDATASIZE) return 0;
	if (superblock->sectorsPerBlock == 0 || superblock->totalDataBlocks == 0) return 0;
	if (superblock->totalInodes == 0 || superblock->inodeSectorCount == 0) return 0;
	if (superblock->rootInodeNumber == 0 ||
	    superblock->rootInodeNumber > superblock->totalInodes) return 0;
	if (superblock->bitmapSectorCount == 0 || superblock->bitmapStartSector == 0) return 0;

	sectorCountOnDisk = diskGetNumSectors(disk);
	if (superblock->totalSectors == 0 ||
	    (unsigned long)superblock->totalSectors != sectorCountOnDisk) return 0;
	if ((unsigned long)superblock->bitmapStartSector + superblock->bitmapSectorCount >
	    sectorCountOnDisk) return 0;
	if ((unsigned long)superblock->dataStartSector +
	    (unsigned long)superblock->totalDataBlocks * superblock->sectorsPerBlock >
	    sectorCountOnDisk)
		return 0;
	if (superblock->dataStartSector <
	    inodeAreaBeginSector() + superblock->inodeSectorCount) return 0;
	return 1;
}

/* Bit 1 = bloco ocupado, bit 0 = bloco livre. O bit 0 e' o menos significativo. */
static int bitmapSet(Disk *disk, unsigned int blockIndex, int isOccupied) {
	unsigned char sectorBuffer[DISK_SECTORDATASIZE];
	unsigned int bitmapByteIndex, bitIndexInByte, bitmapSectorOffset, offsetInSector;
	unsigned char bitMask;

	if (blockIndex >= volumeSuperblock.totalDataBlocks) return -1;
	bitmapByteIndex = blockIndex / 8;
	bitIndexInByte = blockIndex % 8;
	bitmapSectorOffset = bitmapByteIndex / DISK_SECTORDATASIZE;
	offsetInSector = bitmapByteIndex % DISK_SECTORDATASIZE;
	if (bitmapSectorOffset >= volumeSuperblock.bitmapSectorCount) return -1;
	if (diskReadSector(disk, volumeSuperblock.bitmapStartSector + bitmapSectorOffset,
	                   sectorBuffer) < 0) return -1;

	bitMask = (unsigned char)(1u << bitIndexInByte);
	if (isOccupied)
		sectorBuffer[offsetInSector] =
			(unsigned char)(sectorBuffer[offsetInSector] | bitMask);
	else
		sectorBuffer[offsetInSector] =
			(unsigned char)(sectorBuffer[offsetInSector] & (unsigned char)~bitMask);

	return diskWriteSector(disk, volumeSuperblock.bitmapStartSector + bitmapSectorOffset,
	                       sectorBuffer) < 0 ? -1 : 0;
}

static int bitmapIsUsed(Disk *disk, unsigned int blockIndex, int *isOccupied) {
	unsigned char sectorBuffer[DISK_SECTORDATASIZE];
	unsigned int bitmapByteIndex, bitIndexInByte, bitmapSectorOffset, offsetInSector;

	if (blockIndex >= volumeSuperblock.totalDataBlocks) return -1;
	bitmapByteIndex = blockIndex / 8;
	bitIndexInByte = blockIndex % 8;
	bitmapSectorOffset = bitmapByteIndex / DISK_SECTORDATASIZE;
	offsetInSector = bitmapByteIndex % DISK_SECTORDATASIZE;
	if (bitmapSectorOffset >= volumeSuperblock.bitmapSectorCount) return -1;
	if (diskReadSector(disk, volumeSuperblock.bitmapStartSector + bitmapSectorOffset,
	                   sectorBuffer) < 0) return -1;
	*isOccupied = (sectorBuffer[offsetInSector] >> bitIndexInByte) & 1;
	return 0;
}

static unsigned int recountFree(Disk *disk) {
	unsigned int blockIndex, freeBlockCount = 0;
	for (blockIndex = 0; blockIndex < volumeSuperblock.totalDataBlocks; blockIndex++) {
		int isOccupied = 1;
		if (bitmapIsUsed(disk, blockIndex, &isOccupied) < 0)
			return volumeSuperblock.freeDataBlocks;
		if (!isOccupied) freeBlockCount++;
	}
	return freeBlockCount;
}

/* Endereco retornado e' o LBA do primeiro setor do bloco. 0 indica falha:
 * nenhum bloco de dados comeca no setor 0, ocupado pelo superbloco. */
static unsigned int allocBlock(Disk *disk) {
	unsigned char zeroedSector[DISK_SECTORDATASIZE];
	unsigned int blockIndex, sectorIndexInBlock;

	memset(zeroedSector, 0, sizeof(zeroedSector));
	for (blockIndex = 0; blockIndex < volumeSuperblock.totalDataBlocks; blockIndex++) {
		int isOccupied = 1;
		unsigned int blockFirstSector;
		if (bitmapIsUsed(disk, blockIndex, &isOccupied) < 0) return 0;
		if (isOccupied) continue;

		blockFirstSector = volumeSuperblock.dataStartSector +
		                   blockIndex * volumeSuperblock.sectorsPerBlock;
		for (sectorIndexInBlock = 0;
		     sectorIndexInBlock < volumeSuperblock.sectorsPerBlock;
		     sectorIndexInBlock++) {
			if (diskWriteSector(disk, blockFirstSector + sectorIndexInBlock,
			                    zeroedSector) < 0) return 0;
		}
		if (bitmapSet(disk, blockIndex, 1) < 0) return 0;
		if (volumeSuperblock.freeDataBlocks > 0) volumeSuperblock.freeDataBlocks--;
		return blockFirstSector;
	}
	return 0;
}

static int freeBlock(Disk *disk, unsigned int firstSectorAddress) {
	unsigned int sectorsFromDataArea, blockIndex;
	int isOccupied = 0;

	if (firstSectorAddress < volumeSuperblock.dataStartSector ||
	    volumeSuperblock.sectorsPerBlock == 0) return -1;
	sectorsFromDataArea = firstSectorAddress - volumeSuperblock.dataStartSector;
	if (sectorsFromDataArea % volumeSuperblock.sectorsPerBlock != 0) return -1;
	blockIndex = sectorsFromDataArea / volumeSuperblock.sectorsPerBlock;
	if (blockIndex >= volumeSuperblock.totalDataBlocks) return -1;
	if (bitmapIsUsed(disk, blockIndex, &isOccupied) < 0) return -1;
	if (!isOccupied) return 0;
	if (bitmapSet(disk, blockIndex, 0) < 0) return -1;
	volumeSuperblock.freeDataBlocks++;
	return 0;
}

static int initInodeArea(Disk *disk) {
	unsigned int inodesPerSector = inodeNumInodesPerSector();
	unsigned int bytesPerInode = DISK_SECTORDATASIZE / inodesPerSector;
	unsigned int inodeNumberFieldOffset =
		bytesPerInode - 2 * (unsigned int)sizeof(unsigned int);
	unsigned int inodeSectorIndex, slotInSector;
	unsigned char sectorBuffer[DISK_SECTORDATASIZE];

	if (inodesPerSector == 0 || bytesPerInode < 2 * sizeof(unsigned int)) return -1;

	for (inodeSectorIndex = 0;
	     inodeSectorIndex < volumeSuperblock.inodeSectorCount;
	     inodeSectorIndex++) {
		memset(sectorBuffer, 0, sizeof(sectorBuffer));
		for (slotInSector = 0; slotInSector < inodesPerSector; slotInSector++) {
			unsigned int inodeNumber =
				inodeSectorIndex * inodesPerSector + slotInSector + 1;
			unsigned int offsetInSector = slotInSector * bytesPerInode;
			ul2char(inodeNumber, sectorBuffer + offsetInSector + inodeNumberFieldOffset);
		}
		if (diskWriteSector(disk, inodeAreaBeginSector() + inodeSectorIndex,
		                    sectorBuffer) < 0)
			return -1;
	}
	return 0;
}

static int zeroSectors(Disk *disk, unsigned int firstSector, unsigned int sectorCount) {
	unsigned char sectorBuffer[DISK_SECTORDATASIZE];
	unsigned int sectorIndex;
	memset(sectorBuffer, 0, sizeof(sectorBuffer));
	for (sectorIndex = 0; sectorIndex < sectorCount; sectorIndex++) {
		if (diskWriteSector(disk, firstSector + sectorIndex, sectorBuffer) < 0)
			return -1;
	}
	return 0;
}

/* I-node livre: sem bloco, sem tipo e sem referencias. A API trata
 * como livre qualquer i-node cujo primeiro endereco de bloco seja 0,
 * por isso todo arquivo criado recebe ao menos um bloco. */
static unsigned int allocInode(Disk *disk) {
	unsigned int searchStartInode, candidateInodeNumber, inodesAlreadyScanned;

	if (volumeSuperblock.totalInodes == 0) return 0;
	if (nextFreeInodeHint < 1 || nextFreeInodeHint > volumeSuperblock.totalInodes)
		nextFreeInodeHint = 1;

	searchStartInode = nextFreeInodeHint;
	for (inodesAlreadyScanned = 0;
	     inodesAlreadyScanned < volumeSuperblock.totalInodes;
	     inodesAlreadyScanned++) {
		Inode *candidateInode;
		int inodeIsFree;
		candidateInodeNumber =
			((searchStartInode - 1 + inodesAlreadyScanned) %
			 volumeSuperblock.totalInodes) + 1;
		candidateInode = inodeLoad(candidateInodeNumber, disk);
		if (!candidateInode) return 0;
		inodeIsFree = inodeGetBlockAddr(candidateInode, 0) == 0 &&
		              inodeGetFileType(candidateInode) == 0 &&
		              inodeGetRefCount(candidateInode) == 0;
		free(candidateInode);
		if (inodeIsFree) {
			nextFreeInodeHint =
				(candidateInodeNumber % volumeSuperblock.totalInodes) + 1;
			return candidateInodeNumber;
		}
	}
	return 0;
}

static int chainReaches(Disk *disk, Inode *inode, unsigned int blockIndex) {
	unsigned int directBlockCount = inodeNumBlockAddresses();
	unsigned int addressesPerExtension = extSlots();
	unsigned int requiredExtensionIndex, extensionInodeNumber, extensionIndex;

	if (blockIndex < directBlockCount) return 1;
	if (addressesPerExtension == 0) return 0;
	requiredExtensionIndex = (blockIndex - directBlockCount) / addressesPerExtension;
	extensionInodeNumber = inodeGetNextNumber(inode);
	for (extensionIndex = 0; extensionIndex <= requiredExtensionIndex; extensionIndex++) {
		Inode *extensionInode;
		if (extensionInodeNumber == 0) return 0;
		extensionInode = inodeLoad(extensionInodeNumber, disk);
		if (!extensionInode) return 0;
		extensionInodeNumber = inodeGetNextNumber(extensionInode);
		free(extensionInode);
	}
	return 1;
}

static unsigned int blockAddress(Disk *disk, Inode *inode, unsigned int blockIndex) {
	if (!inode || !chainReaches(disk, inode, blockIndex)) return 0;
	return inodeGetBlockAddr(inode, blockIndex);
}

static unsigned int countAllocatedBlocks(Disk *disk, Inode *inode) {
	unsigned int directBlockCount = inodeNumBlockAddresses();
	unsigned int allocatedBlockCount = 0;
	unsigned int blockIndex;

	for (blockIndex = 0; blockIndex < directBlockCount; blockIndex++) {
		if (inodeGetBlockAddr(inode, blockIndex) == 0) return allocatedBlockCount;
		allocatedBlockCount++;
	}
	while (allocatedBlockCount <= volumeSuperblock.totalDataBlocks + directBlockCount) {
		unsigned int blockFirstSector;
		if (!chainReaches(disk, inode, allocatedBlockCount)) break;
		blockFirstSector = inodeGetBlockAddr(inode, allocatedBlockCount);
		if (blockFirstSector == 0) break;
		allocatedBlockCount++;
	}
	return allocatedBlockCount;
}

static int ensureBlocks(Disk *disk, Inode *inode, unsigned int sizeNeededBytes) {
	unsigned int requiredBlockCount = 1;
	unsigned int allocatedBlockCount;

	if (sizeNeededBytes > 0) {
		requiredBlockCount =
			(sizeNeededBytes + volumeSuperblock.blockSizeBytes - 1) /
			volumeSuperblock.blockSizeBytes;
		if (requiredBlockCount < 1) requiredBlockCount = 1;
	}
	allocatedBlockCount = countAllocatedBlocks(disk, inode);
	while (allocatedBlockCount < requiredBlockCount) {
		unsigned int newBlockFirstSector = allocBlock(disk);
		if (newBlockFirstSector == 0) return -1;
		if (inodeAddBlock(inode, newBlockFirstSector) != 0) {
			freeBlock(disk, newBlockFirstSector);
			return -1;
		}
		allocatedBlockCount++;
	}
	return 0;
}

static int ioBytes(Disk *disk, Inode *inode, unsigned int byteOffset, char *buffer,
                   unsigned int byteCount, int isWriting) {
	unsigned int bytesTransferred = 0;

	if (byteCount == 0) return 0;
	if (!buffer) return -1;
	if (byteCount > 0x7fffffffu) return -1;

	while (bytesTransferred < byteCount) {
		unsigned int currentPosition = byteOffset + bytesTransferred;
		unsigned int blockIndex, offsetInsideBlock, sectorIndexInBlock;
		unsigned int offsetInsideSector, bytesInSector, blockFirstSector;
		unsigned char sectorBuffer[DISK_SECTORDATASIZE];

		if (currentPosition < byteOffset) return -1;
		blockIndex = currentPosition / volumeSuperblock.blockSizeBytes;
		offsetInsideBlock = currentPosition % volumeSuperblock.blockSizeBytes;
		blockFirstSector = blockAddress(disk, inode, blockIndex);
		if (blockFirstSector == 0) return -1;

		sectorIndexInBlock = offsetInsideBlock / DISK_SECTORDATASIZE;
		offsetInsideSector = offsetInsideBlock % DISK_SECTORDATASIZE;
		if (sectorIndexInBlock >= volumeSuperblock.sectorsPerBlock) return -1;
		if (diskReadSector(disk, blockFirstSector + sectorIndexInBlock,
		                   sectorBuffer) < 0) return -1;

		bytesInSector = DISK_SECTORDATASIZE - offsetInsideSector;
		if (bytesInSector > byteCount - bytesTransferred)
			bytesInSector = byteCount - bytesTransferred;

		if (isWriting) {
			memcpy(sectorBuffer + offsetInsideSector,
			       buffer + bytesTransferred, bytesInSector);
			if (diskWriteSector(disk, blockFirstSector + sectorIndexInBlock,
			                    sectorBuffer) < 0) return -1;
		} else {
			memcpy(buffer + bytesTransferred,
			       sectorBuffer + offsetInsideSector, bytesInSector);
		}
		bytesTransferred += bytesInSector;
	}
	return (int)bytesTransferred;
}

static int writeBytes(Disk *disk, Inode *inode, unsigned int byteOffset,
                      const char *buffer, unsigned int byteCount) {
	unsigned int endOffset, previousSizeBytes;
	int bytesWritten;

	if (byteCount == 0) return 0;
	if (!buffer) return -1;
	if (byteOffset > 0xffffffffu - byteCount) return -1;
	endOffset = byteOffset + byteCount;
	previousSizeBytes = inodeGetFileSize(inode);
	if (ensureBlocks(disk, inode,
	                 endOffset > previousSizeBytes ? endOffset : previousSizeBytes) < 0)
		return -1;

	if (byteOffset > previousSizeBytes) {
		unsigned int gapByteCount = byteOffset - previousSizeBytes;
		unsigned int zeroFillOffset = previousSizeBytes;
		unsigned char zeroedSector[DISK_SECTORDATASIZE];
		memset(zeroedSector, 0, sizeof(zeroedSector));
		while (gapByteCount > 0) {
			unsigned int bytesToWrite =
				gapByteCount > DISK_SECTORDATASIZE ? DISK_SECTORDATASIZE : gapByteCount;
			if (ioBytes(disk, inode, zeroFillOffset,
			            (char *)zeroedSector, bytesToWrite, 1) < 0) return -1;
			zeroFillOffset += bytesToWrite;
			gapByteCount -= bytesToWrite;
		}
	}

	bytesWritten = ioBytes(disk, inode, byteOffset, (char *)buffer, byteCount, 1);
	if (bytesWritten < 0) return -1;
	if (endOffset > inodeGetFileSize(inode)) {
		inodeSetFileSize(inode, endOffset);
		if (inodeSave(inode) < 0) return -1;
	}
	return bytesWritten;
}

static int readBytes(Disk *disk, Inode *inode, unsigned int byteOffset,
                     char *buffer, unsigned int byteCount) {
	unsigned int fileSizeBytes = inodeGetFileSize(inode);
	if (byteCount == 0) return 0;
	if (!buffer) return -1;
	if (byteOffset >= fileSizeBytes) return 0;
	if (byteOffset > 0xffffffffu - byteCount || byteOffset + byteCount > fileSizeBytes)
		byteCount = fileSizeBytes - byteOffset;
	return ioBytes(disk, inode, byteOffset, buffer, byteCount, 0);
}

static int releaseInode(Disk *disk, unsigned int inodeNumber) {
	Inode *inode;
	unsigned int allocatedBlockCount, blockIndex;

	if (inodeNumber == volumeSuperblock.rootInodeNumber) return -1;
	inode = inodeLoad(inodeNumber, disk);
	if (!inode) return -1;
	allocatedBlockCount = countAllocatedBlocks(disk, inode);
	for (blockIndex = 0; blockIndex < allocatedBlockCount; blockIndex++) {
		unsigned int blockFirstSector = blockAddress(disk, inode, blockIndex);
		if (blockFirstSector) freeBlock(disk, blockFirstSector);
	}
	if (inodeClear(inode) != 0) {
		free(inode);
		return -1;
	}
	free(inode);
	return 0;
}

static int lookupName(Disk *disk, unsigned int directoryInodeNumber, const char *entryName,
                      unsigned int *childInodeNumber) {
	Inode *directoryInode;
	unsigned int directorySizeBytes, entrySize, entryOffset;

	directoryInode = inodeLoad(directoryInodeNumber, disk);
	if (!directoryInode) return -1;
	if (inodeGetFileType(directoryInode) != FILETYPE_DIR) {
		free(directoryInode);
		return -1;
	}
	directorySizeBytes = inodeGetFileSize(directoryInode);
	entrySize = dirEntrySize();
	for (entryOffset = 0;
	     entryOffset + entrySize <= directorySizeBytes;
	     entryOffset += entrySize) {
		unsigned char entryBytes[MYFS_ENTRY_SIZE];
		unsigned int entryInodeNumber;
		char storedEntryName[MAX_FILENAME_LENGTH + 1];
		if (ioBytes(disk, directoryInode, entryOffset,
		            (char *)entryBytes, entrySize, 0) != (int)entrySize) {
			free(directoryInode);
			return -1;
		}
		unpackEntry(entryBytes, &entryInodeNumber, storedEntryName);
		if (entryInodeNumber != 0 && strcmp(storedEntryName, entryName) == 0) {
			*childInodeNumber = entryInodeNumber;
			free(directoryInode);
			return 1;
		}
	}
	free(directoryInode);
	return 0;
}

static int dirInsert(Disk *disk, unsigned int directoryInodeNumber, const char *entryName,
                     unsigned int childInodeNumber) {
	Inode *directoryInode;
	unsigned int directorySizeBytes, entrySize, entryOffset, freeEntryOffset;
	int foundFreeEntry = 0;
	unsigned char entryBytes[MYFS_ENTRY_SIZE];
	int insertResult;

	if (!entryName || entryName[0] == '\0' || strlen(entryName) > MAX_FILENAME_LENGTH)
		return -1;
	if (strchr(entryName, '/') != NULL) return -1;
	directoryInode = inodeLoad(directoryInodeNumber, disk);
	if (!directoryInode) return -1;
	if (inodeGetFileType(directoryInode) != FILETYPE_DIR) {
		free(directoryInode);
		return -1;
	}

	directorySizeBytes = inodeGetFileSize(directoryInode);
	entrySize = dirEntrySize();
	freeEntryOffset = 0;
	for (entryOffset = 0;
	     entryOffset + entrySize <= directorySizeBytes;
	     entryOffset += entrySize) {
		unsigned int entryInodeNumber;
		char storedEntryName[MAX_FILENAME_LENGTH + 1];
		if (ioBytes(disk, directoryInode, entryOffset,
		            (char *)entryBytes, entrySize, 0) != (int)entrySize) {
			free(directoryInode);
			return -1;
		}
		unpackEntry(entryBytes, &entryInodeNumber, storedEntryName);
		if (entryInodeNumber == 0 && !foundFreeEntry) {
			foundFreeEntry = 1;
			freeEntryOffset = entryOffset;
		} else if (entryInodeNumber != 0 && strcmp(storedEntryName, entryName) == 0) {
			free(directoryInode);
			return -1;
		}
	}

	packEntry(entryBytes, childInodeNumber, entryName);
	if (foundFreeEntry)
		insertResult = ioBytes(disk, directoryInode, freeEntryOffset,
		                       (char *)entryBytes, entrySize, 1) == (int)entrySize ? 0 : -1;
	else
		insertResult = writeBytes(disk, directoryInode, directorySizeBytes,
		                          (const char *)entryBytes, entrySize) == (int)entrySize ? 0 : -1;

	free(directoryInode);
	return insertResult;
}

static unsigned int createObject(Disk *disk, unsigned int parentInodeNumber,
                                 const char *entryName, unsigned int fileType) {
	unsigned int newInodeNumber, blockFirstSector;
	Inode *inode;

	if (!entryName || strcmp(entryName, ".") == 0 || strcmp(entryName, "..") == 0)
		return 0;
	newInodeNumber = allocInode(disk);
	if (newInodeNumber == 0) return 0;
	inode = inodeLoad(newInodeNumber, disk);
	if (!inode) return 0;

	blockFirstSector = allocBlock(disk);
	if (blockFirstSector == 0) {
		free(inode);
		return 0;
	}
	inodeSetFileType(inode, fileType);
	inodeSetFileSize(inode, 0);
	inodeSetRefCount(inode, 1);
	inodeSetOwner(inode, 0);
	inodeSetGroupOwner(inode, parentInodeNumber);
	inodeSetPermission(inode, 0777);
	if (inodeAddBlock(inode, blockFirstSector) != 0) {
		freeBlock(disk, blockFirstSector);
		free(inode);
		return 0;
	}
	free(inode);

	if (dirInsert(disk, parentInodeNumber, entryName, newInodeNumber) != 0) {
		releaseInode(disk, newInodeNumber);
		return 0;
	}
	return newInodeNumber;
}

static const char *nextComponent(const char *path, char *componentName) {
	const char *pathCursor = path;
	unsigned int componentLength = 0;
	while (*pathCursor == '/') pathCursor++;
	if (*pathCursor == '\0') {
		componentName[0] = '\0';
		return pathCursor;
	}
	while (*pathCursor && *pathCursor != '/') {
		if (componentLength >= MAX_FILENAME_LENGTH) return NULL;
		componentName[componentLength++] = *pathCursor++;
	}
	componentName[componentLength] = '\0';
	return pathCursor;
}

static int objectType(Disk *disk, unsigned int inodeNumber, unsigned int *fileType) {
	Inode *inode = inodeLoad(inodeNumber, disk);
	if (!inode) return -1;
	*fileType = inodeGetFileType(inode);
	free(inode);
	return 0;
}

static int resolvePath(Disk *disk, const char *path, unsigned int expectedFileType,
                       int createIfMissing, unsigned int *resolvedInodeNumber) {
	unsigned int currentInodeNumber;
	const char *pathCursor;
	char componentName[MAX_FILENAME_LENGTH + 1];

	if (!path || path[0] == '\0' || !resolvedInodeNumber) return -1;
	currentInodeNumber = volumeSuperblock.rootInodeNumber;
	pathCursor = path;

	pathCursor = nextComponent(pathCursor, componentName);
	if (!pathCursor) return -1;
	if (componentName[0] == '\0') {
		if (expectedFileType == FILETYPE_REGULAR) return -1;
		*resolvedInodeNumber = currentInodeNumber;
		return 0;
	}

	for (;;) {
		char nextComponentName[MAX_FILENAME_LENGTH + 1];
		const char *remainder;
		int isFinalComponent;
		unsigned int childInodeNumber = 0;
		unsigned int componentFileType = 0;
		int componentWasFound;

		remainder = nextComponent(pathCursor, nextComponentName);
		if (!remainder) return -1;
		isFinalComponent = nextComponentName[0] == '\0';
		/* Barra no final so faz sentido para diretorio (/docs/). */
		if (isFinalComponent && *pathCursor == '/' &&
		    expectedFileType != FILETYPE_DIR) return -1;

		if (strcmp(componentName, ".") == 0) {
			if (objectType(disk, currentInodeNumber, &componentFileType) < 0) return -1;
			if (isFinalComponent) {
				if (componentFileType != expectedFileType) return -1;
				*resolvedInodeNumber = currentInodeNumber;
				return 0;
			}
		} else if (strcmp(componentName, "..") == 0) {
			Inode *currentInode = inodeLoad(currentInodeNumber, disk);
			unsigned int parentInodeNumber;
			if (!currentInode) return -1;
			parentInodeNumber = inodeGetGroupOwner(currentInode);
			free(currentInode);
			if (parentInodeNumber == 0 ||
			    parentInodeNumber > volumeSuperblock.totalInodes)
				parentInodeNumber = volumeSuperblock.rootInodeNumber;
			currentInodeNumber = parentInodeNumber;
			if (isFinalComponent) {
				if (objectType(disk, currentInodeNumber, &componentFileType) < 0)
					return -1;
				if (componentFileType != expectedFileType) return -1;
				*resolvedInodeNumber = currentInodeNumber;
				return 0;
			}
		} else {
			componentWasFound = lookupName(disk, currentInodeNumber,
			                               componentName, &childInodeNumber);
			if (componentWasFound < 0) return -1;
			if (!componentWasFound) {
				if (!isFinalComponent || !createIfMissing || expectedFileType == 0)
					return -1;
				childInodeNumber = createObject(disk, currentInodeNumber,
				                                componentName, expectedFileType);
				if (childInodeNumber == 0) return -1;
				*resolvedInodeNumber = childInodeNumber;
				return 0;
			}
			if (objectType(disk, childInodeNumber, &componentFileType) < 0) return -1;
			if (!isFinalComponent) {
				if (componentFileType != FILETYPE_DIR) return -1;
				currentInodeNumber = childInodeNumber;
			} else {
				if (componentFileType != expectedFileType) return -1;
				*resolvedInodeNumber = childInodeNumber;
				return 0;
			}
		}

		if (isFinalComponent) {
			*resolvedInodeNumber = currentInodeNumber;
			return 0;
		}
		memcpy(componentName, nextComponentName, sizeof(componentName));
		pathCursor = remainder;
	}
}

static int openCount(unsigned int inodeNumber) {
	int descriptorIndex, matchingOpenCount = 0;
	for (descriptorIndex = 0; descriptorIndex < MAX_FDS; descriptorIndex++) {
		if (openFiles[descriptorIndex].isOpen &&
		    openFiles[descriptorIndex].inodeNumber == inodeNumber &&
		    openFiles[descriptorIndex].disk == mountedDisk)
			matchingOpenCount++;
	}
	return matchingOpenCount;
}

static OpenFile *fdGet(int fileDescriptor, unsigned int expectedFileType) {
	OpenFile *openFile;
	if (!isFileSystemMounted) return NULL;
	if (fileDescriptor < 1 || fileDescriptor > MAX_FDS) return NULL;
	openFile = &openFiles[fileDescriptor - 1];
	if (!openFile->isOpen || openFile->disk != mountedDisk) return NULL;
	if (expectedFileType && openFile->fileType != expectedFileType) return NULL;
	return openFile;
}

static int allocFd(Disk *disk, unsigned int inodeNumber, unsigned int fileType) {
	int descriptorIndex;
	for (descriptorIndex = 0; descriptorIndex < MAX_FDS; descriptorIndex++) {
		if (!openFiles[descriptorIndex].isOpen) {
			openFiles[descriptorIndex].isOpen = 1;
			openFiles[descriptorIndex].fileType = fileType;
			openFiles[descriptorIndex].inodeNumber = inodeNumber;
			openFiles[descriptorIndex].currentOffset = 0;
			openFiles[descriptorIndex].disk = disk;
			return descriptorIndex + 1;
		}
	}
	return -1;
}

static int closeCommon(int fileDescriptor, unsigned int fileType) {
	OpenFile *openFile;
	unsigned int inodeNumber;
	Disk *disk;
	Inode *inode;
	unsigned int referenceCount;

	openFile = fdGet(fileDescriptor, fileType);
	if (!openFile) return -1;
	inodeNumber = openFile->inodeNumber;
	disk = openFile->disk;
	openFile->isOpen = 0;

	inode = inodeLoad(inodeNumber, disk);
	if (!inode) return 0;
	referenceCount = inodeGetRefCount(inode);
	free(inode);
	if (referenceCount == 0 && openCount(inodeNumber) == 0)
		releaseInode(disk, inodeNumber);
	return 0;
}

static int computeLayout(unsigned int totalSectors, unsigned int blockSizeBytes,
                         Superblock *layout) {
	unsigned int sectorsPerBlock, inodesPerSector, inodeSectorCount;

	if (blockSizeBytes < DISK_SECTORDATASIZE ||
	    blockSizeBytes % DISK_SECTORDATASIZE != 0)
		return -1;
	sectorsPerBlock = blockSizeBytes / DISK_SECTORDATASIZE;
	inodesPerSector = inodeNumInodesPerSector();
	if (sectorsPerBlock == 0 || inodesPerSector == 0 || totalSectors < 4) return -1;

	inodeSectorCount = totalSectors / 8;
	if (inodeSectorCount < 1) inodeSectorCount = 1;

	while (1) {
		unsigned int sectorsBeforeBitmap = 2 + inodeSectorCount;
		unsigned int sectorsAfterInodes;
		unsigned int bitmapSectorCount;

		if (sectorsBeforeBitmap >= totalSectors) {
			if (inodeSectorCount == 1) return -1;
			inodeSectorCount--;
			continue;
		}
		sectorsAfterInodes = totalSectors - sectorsBeforeBitmap;
		for (bitmapSectorCount = 1;
		     bitmapSectorCount < sectorsAfterInodes;
		     bitmapSectorCount++) {
			unsigned int dataSectorCount = sectorsAfterInodes - bitmapSectorCount;
			unsigned int dataBlockCount = dataSectorCount / sectorsPerBlock;
			unsigned int bitmapByteCount, bitmapSectorsNeeded;

			if (dataBlockCount < 1) break;
			bitmapByteCount = (dataBlockCount + 7) / 8;
			bitmapSectorsNeeded =
				(bitmapByteCount + DISK_SECTORDATASIZE - 1) / DISK_SECTORDATASIZE;
			if (bitmapSectorsNeeded <= bitmapSectorCount) {
				bitmapSectorCount = bitmapSectorsNeeded;
				dataSectorCount = sectorsAfterInodes - bitmapSectorCount;
				dataBlockCount = dataSectorCount / sectorsPerBlock;
				if (dataBlockCount < 1) break;
				bitmapByteCount = (dataBlockCount + 7) / 8;
				bitmapSectorsNeeded =
					(bitmapByteCount + DISK_SECTORDATASIZE - 1) / DISK_SECTORDATASIZE;
				if (bitmapSectorsNeeded > bitmapSectorCount) break;

				memset(layout, 0, sizeof(*layout));
				layout->magicNumber = MYFS_MAGIC;
				layout->blockSizeBytes = blockSizeBytes;
				layout->sectorsPerBlock = sectorsPerBlock;
				layout->totalSectors = totalSectors;
				layout->inodeSectorCount = inodeSectorCount;
				layout->totalInodes = inodeSectorCount * inodesPerSector;
				layout->bitmapStartSector = 2 + inodeSectorCount;
				layout->bitmapSectorCount = bitmapSectorCount;
				layout->dataStartSector =
					layout->bitmapStartSector + bitmapSectorCount;
				layout->totalDataBlocks = dataBlockCount;
				layout->freeDataBlocks = dataBlockCount;
				layout->rootInodeNumber = MYFS_ROOT_INUMBER;
				return 0;
			}
		}
		if (inodeSectorCount == 1) return -1;
		inodeSectorCount--;
	}
}

static int createRoot(Disk *disk) {
	Inode *rootInode;
	unsigned int rootBlockFirstSector;

	rootInode = inodeLoad(MYFS_ROOT_INUMBER, disk);
	if (!rootInode) return -1;
	rootBlockFirstSector = allocBlock(disk);
	if (rootBlockFirstSector == 0) {
		free(rootInode);
		return -1;
	}
	inodeSetFileType(rootInode, FILETYPE_DIR);
	inodeSetFileSize(rootInode, 0);
	inodeSetRefCount(rootInode, 1);
	inodeSetOwner(rootInode, 0);
	inodeSetGroupOwner(rootInode, MYFS_ROOT_INUMBER);
	inodeSetPermission(rootInode, 0777);
	if (inodeAddBlock(rootInode, rootBlockFirstSector) != 0) {
		freeBlock(disk, rootBlockFirstSector);
		free(rootInode);
		return -1;
	}
	free(rootInode);
	volumeSuperblock.rootInodeNumber = MYFS_ROOT_INUMBER;
	nextFreeInodeHint = 2;
	return 0;
}

int myFSIsIdle (Disk *d) {
	int descriptorIndex;
	if (!d) return 0;
	for (descriptorIndex = 0; descriptorIndex < MAX_FDS; descriptorIndex++) {
		if (openFiles[descriptorIndex].isOpen &&
		    openFiles[descriptorIndex].disk == d) return 0;
	}
	return 1;
}

int myFSFormat (Disk *d, unsigned int blockSize) {
	unsigned long sectorCountOnDisk;
	int descriptorIndex;

	if (!d || blockSize == 0) return -1;
	if (isFileSystemMounted && mountedDisk == d) return -1;
	for (descriptorIndex = 0; descriptorIndex < MAX_FDS; descriptorIndex++) {
		if (openFiles[descriptorIndex].isOpen &&
		    openFiles[descriptorIndex].disk == d) return -1;
	}

	sectorCountOnDisk = diskGetNumSectors(d);
	if (sectorCountOnDisk == 0 || sectorCountOnDisk > 0xfffffffful) return -1;
	if (computeLayout((unsigned int)sectorCountOnDisk, blockSize, &volumeSuperblock) < 0)
		return -1;

	if (saveSuperblock(d) < 0) return -1;
	if (zeroSectors(d, 1, 1) < 0) return -1;
	if (zeroSectors(d, volumeSuperblock.bitmapStartSector,
	                volumeSuperblock.bitmapSectorCount) < 0) return -1;
	if (initInodeArea(d) < 0) return -1;
	if (createRoot(d) < 0) return -1;
	if (saveSuperblock(d) < 0) return -1;

	if (volumeSuperblock.totalDataBlocks > 0x7fffffffu) return -1;
	return (int)volumeSuperblock.totalDataBlocks;
}

int myFSxMount (Disk *d, int x) {
	Superblock superblockFromDisk;
	Inode *rootInode;
	unsigned int freeBlockCount;
	int isMountRequest = (x == 1);
	int isUnmountRequest = (x == 0);

	if (!d) return 0;

	if (isMountRequest) {
		if (isFileSystemMounted) return 0;
		if (loadSuperblock(d, &superblockFromDisk) < 0) return 0;
		if (!superblockSane(d, &superblockFromDisk)) return 0;
		volumeSuperblock = superblockFromDisk;
		rootInode = inodeLoad(volumeSuperblock.rootInodeNumber, d);
		if (!rootInode) return 0;
		if (inodeGetFileType(rootInode) != FILETYPE_DIR ||
		    inodeGetBlockAddr(rootInode, 0) == 0) {
			free(rootInode);
			return 0;
		}
		free(rootInode);
		freeBlockCount = recountFree(d);
		volumeSuperblock.freeDataBlocks = freeBlockCount;
		mountedDisk = d;
		isFileSystemMounted = 1;
		nextFreeInodeHint = 1;
		if (saveSuperblock(d) < 0) {
			isFileSystemMounted = 0;
			mountedDisk = NULL;
			return 0;
		}
		return 1;
	}

	if (isUnmountRequest) {
		if (!isFileSystemMounted || mountedDisk != d) return 0;
		if (!myFSIsIdle(d)) return 0;
		if (saveSuperblock(d) < 0) return 0;
		isFileSystemMounted = 0;
		mountedDisk = NULL;
		return 1;
	}
	return 0;
}

int myFSOpen (Disk *d, const char *path) {
	unsigned int inodeNumber;
	if (!isFileSystemMounted || d != mountedDisk || !path) return -1;
	if (resolvePath(d, path, FILETYPE_REGULAR, 1, &inodeNumber) != 0) return -1;
	return allocFd(d, inodeNumber, FILETYPE_REGULAR);
}

int myFSRead (int fd, char *buf, unsigned int nbytes) {
	OpenFile *openFile;
	Inode *inode;
	int bytesTransferred;

	openFile = fdGet(fd, FILETYPE_REGULAR);
	if (!openFile) return -1;
	if (nbytes == 0) return 0;
	if (!buf) return -1;
	inode = inodeLoad(openFile->inodeNumber, openFile->disk);
	if (!inode) return -1;
	bytesTransferred = readBytes(openFile->disk, inode, openFile->currentOffset,
	                             buf, nbytes);
	free(inode);
	if (bytesTransferred < 0) return -1;
	openFile->currentOffset += (unsigned int)bytesTransferred;
	return bytesTransferred;
}

int myFSWrite (int fd, const char *buf, unsigned int nbytes) {
	OpenFile *openFile;
	Inode *inode;
	int bytesTransferred;

	openFile = fdGet(fd, FILETYPE_REGULAR);
	if (!openFile) return -1;
	if (nbytes == 0) return 0;
	if (!buf) return -1;
	inode = inodeLoad(openFile->inodeNumber, openFile->disk);
	if (!inode) return -1;
	bytesTransferred = writeBytes(openFile->disk, inode, openFile->currentOffset,
	                              buf, nbytes);
	free(inode);
	if (bytesTransferred < 0) return -1;
	openFile->currentOffset += (unsigned int)bytesTransferred;
	return bytesTransferred;
}

int myFSClose (int fd) {
	return closeCommon(fd, FILETYPE_REGULAR);
}

//Funcao para abertura de um diretorio, a partir do caminho
//especificado em path, no disco indicado por d, no modo Read/Write,
//criando o diretorio se nao existir. Retorna um descritor de arquivo,
//em caso de sucesso. Retorna -1, caso contrario.
int myFSOpenDir (Disk *d, const char *path) {
	return -1;
}

//Funcao para a leitura de um diretorio, identificado por um descritor
//de arquivo existente. Os dados lidos correspondem a uma entrada de
//diretorio na posicao atual do cursor no diretorio. O nome da entrada
//e' copiado para filename, como uma string terminada em \0 (max 255+1).
//O numero do inode correspondente 'a entrada e' copiado para inumber.
//Retorna 1 se uma entrada foi lida, 0 se fim de diretorio ou -1 caso
//mal sucedido
int myFSReadDir (int fd, char *filename, unsigned int *inumber) {
	return -1;
}

//Funcao para adicionar uma entrada a um diretorio, identificado por um
//descritor de arquivo existente. A nova entrada tera' o nome indicado
//por filename e apontara' para o numero de i-node indicado por inumber.
//Retorna 0 caso bem sucedido, ou -1 caso contrario.
int myFSLink (int fd, const char *filename, unsigned int inumber) {
	return -1;
}

//Funcao para remover uma entrada existente em um diretorio, 
//identificado por um descritor de arquivo existente. A entrada e'
//identificada pelo nome indicado em filename. Retorna 0 caso bem
//sucedido, ou -1 caso contrario.
int myFSUnlink (int fd, const char *filename) {
	return -1;
}

//Funcao para fechar um diretorio, identificado por um descritor de
//arquivo existente. Retorna 0 caso bem sucedido, ou -1 caso contrario.	
int myFSCloseDir (int fd) {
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
	int registrationResult;
	if (isFileSystemRegistered) return 0;
	memset(openFiles, 0, sizeof(openFiles));
	registrationResult = vfsRegisterFS(&myfsInfo);
	if (registrationResult < 0) return -1;
	isFileSystemRegistered = 1;
	return registrationResult;
}
