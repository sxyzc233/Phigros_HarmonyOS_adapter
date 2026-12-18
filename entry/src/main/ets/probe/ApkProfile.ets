export interface ApkFingerprint { name: string; size: number; crc: number; }
export const APK_PROFILE_ID: string = '4.2.0';
export const APK_DOWNLOAD_BYTES: number = 2506353760;
export const APK_DOWNLOAD_SHA256: string = '98bab52feb8ecf4f990c0faa5df9d590cf4f436a26ad695995026e3103ee5a87';
export const APK_ASSET_COUNT: number = 3509;
export const APK_ASSET_INDEX: string = '39E0CE8AE027B24A9A903B1DABB94B076C62092E997201BAA7DF99EDE6D82565';
export const APK_FINGERPRINTS: ApkFingerprint[] = [
  { name: 'lib/arm64-v8a/libunity.so', size: 20253848, crc: 0x44322af8 },
  { name: 'lib/arm64-v8a/libil2cpp.so', size: 71740320, crc: 0xed9509f1 },
  { name: 'lib/arm64-v8a/libmain.so', size: 6728, crc: 0x581468ea },
  { name: 'lib/arm64-v8a/libnativeaudioe7.so', size: 108544, crc: 0xcdc4fc99 },
  { name: 'assets/bin/Data/Managed/Metadata/global-metadata.dat', size: 11289328, crc: 0x03abb61d },
  { name: 'assets/bin/Data/boot.config', size: 151, crc: 0x20ebc2fd }
];
