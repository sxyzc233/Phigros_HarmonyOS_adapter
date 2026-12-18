import { fileIo, picker } from '@kit.CoreFileKit';
import { AbilityConstant, common } from '@kit.AbilityKit';
import probe from 'libtransprobe.so';

let directory: string = '';
let started: number = 0;
let recovered: boolean = false;

export function startLogs(path: string, reason: AbilityConstant.LastExitReason): void {
  if (!probe.diagnosticCommand(path)) return;
  directory = path + '/phigros-';
  started = Date.now();
  if (reason === AbilityConstant.LastExitReason.CPP_CRASH || reason === AbilityConstant.LastExitReason.JS_ERROR) {
    recovered = probe.diagnosticCommand('APP_CRASH');
  } else if (reason === AbilityConstant.LastExitReason.APP_FREEZE) {
    recovered = probe.diagnosticCommand('APP_FREEZE');
  }
  probe.diagnosticCommand('session');
}

export function saveIncident(kind: string, time: number): void {
  // HiAppEvent can deliver the same exit again after startup.
  if (time < started && (recovered || hasIncident())) return;
  if (probe.diagnosticCommand(kind)) recovered = true;
}

export function hasIncident(): boolean {
  try { return directory.length > 0 && fileIo.accessSync(directory + 'incident.log'); }
  catch (_) { return false; }
}

export async function exportLogs(context: common.UIAbilityContext, incident: boolean): Promise<string> {
  if (!probe.diagnosticCommand('flush')) throw new Error('日志写入失败');
  if (!incident && !fileIo.accessSync(directory + 'live.log') && !fileIo.accessSync(directory + 'older.log')) {
    return '暂无日志，请先开启详细日志并复现问题';
  }
  const pickerView = new picker.DocumentViewPicker(context);
  const prefix: string = incident ? 'Phigros-incident-' : 'Phigros-';
  const uris = await pickerView.save({ newFileNames: [prefix + Date.now() + '.log'] });
  if (uris.length === 0) return '已取消保存';
  if (!probe.diagnosticCommand('flush')) throw new Error('日志写入失败');
  const names: string[] = incident ? ['incident-old.log', 'incident.log'] : ['older.log', 'live.log'];
  // Hold open files and copy only the original lengths even if rotation happens during export.
  const sources: fileIo.File[] = [];
  const sizes: number[] = [];
  try {
    for (const name of names) {
      const path = directory + name;
      if (!fileIo.accessSync(path)) continue;
      const file = fileIo.openSync(path, fileIo.OpenMode.READ_ONLY);
      sources.push(file);
      sizes.push(fileIo.statSync(file.fd).size);
    }
    if (sources.length === 0) return '暂无日志';
    const output = await fileIo.open(uris[0], fileIo.OpenMode.WRITE_ONLY | fileIo.OpenMode.TRUNC);
    try {
      const buffer = new ArrayBuffer(65536);
      for (let i = 0; i < sources.length; ++i) {
        let remaining = sizes[i];
        while (remaining > 0) {
          const count = await fileIo.read(sources[i].fd, buffer, { length: Math.min(remaining, buffer.byteLength) });
          if (count <= 0) throw new Error('日志读取失败');
          let offset = 0;
          while (offset < count) {
            const n = await fileIo.write(output.fd, buffer.slice(offset, count));
            if (n <= 0) throw new Error('日志保存失败');
            offset += n;
          }
          remaining -= count;
        }
      }
      await fileIo.fsync(output.fd);
    } finally { await fileIo.close(output); }
    return '已保存到所选位置';
  } finally {
    for (const source of sources) fileIo.closeSync(source);
  }
}
