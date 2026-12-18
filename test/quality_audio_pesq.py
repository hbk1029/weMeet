"""
音频质量评测：PESQ MOS
用法: python quality_audio_pesq.py <ref_dir> <deg_dir>
读取 ref_audio.pcm/tsv 和 deg_audio.pcm/tsv，captureMs 窗口对齐后计算 PESQ WB MOS。
"""
import sys
import os
import struct
import numpy as np

try:
    from scipy.signal import resample_poly
    from pesq import pesq
except ImportError:
    resample_poly = None
    pesq = None


def load_pcm_chunks(pcm_path, tsv_path):
    """从 .pcm + .tsv 加载 (captureMs, pcm16_samples) 列表"""
    with open(pcm_path, 'rb') as f:
        raw = f.read()

    chunks = []
    with open(tsv_path, 'r') as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("capture_ms"):
                continue
            parts = line.split('\t')
            capture_ms = int(parts[0])
            offset = int(parts[1])
            size = int(parts[2])
            pcm16 = np.frombuffer(raw[offset:offset + size], dtype=np.int16)
            chunks.append((capture_ms, pcm16))

    return chunks


def align_chunks(ref_chunks, deg_chunks):
    """跨进程时钟独立，按相对顺序配对（双方帧序一致）"""
    ref_chunks.sort(key=lambda x: x[0])
    deg_chunks.sort(key=lambda x: x[0])

    # 取较短方的帧数，顺序配对
    n = min(len(ref_chunks), len(deg_chunks))
    pairs = [(ref_chunks[i][1], deg_chunks[i][1]) for i in range(n)]
    return pairs


def resample_to_16k(pcm48):
    """48kHz → 16kHz 抗混叠降采样（PESQ 要求 8k 或 16k）"""
    # resample_poly: up=1, down=3 (48k/3=16k)
    return resample_poly(pcm48.astype(np.float64), 1, 3).astype(np.int16)


def compute_pesq_mos(pairs):
    """将帧累积为~2秒段后计算 PESQ WB MOS（PESQ 要求 >=0.25s）"""
    # 每 100 帧累积为 1 段（20ms×100=2s），段间 50% 重叠
    seg_frames = 100
    step = 50
    scores = []
    for start in range(0, len(pairs) - seg_frames + 1, step):
        ref_cat = np.concatenate([p[0] for p in pairs[start:start + seg_frames]])
        deg_cat = np.concatenate([p[1] for p in pairs[start:start + seg_frames]])
        min_len = min(len(ref_cat), len(deg_cat))
        ref_16k = resample_to_16k(ref_cat[:min_len])
        deg_16k = resample_to_16k(deg_cat[:min_len])
        try:
            mos = pesq(16000, ref_16k, deg_16k, 'wb')
            scores.append(mos)
        except Exception as e:
            # 仅打印前 3 个错误
            if len(scores) == 0:
                print(f"  [WARN] PESQ 失败: {e}")
    return scores


def main(ref_dir, deg_dir):
    if resample_poly is None or pesq is None:
        print("PESQ optional dependencies are missing; status=missing")
        return {"status": "missing", "missing_dependencies": ["scipy", "pesq"]}
    ref_pcm = os.path.join(ref_dir, 'ref_audio.pcm')
    ref_tsv = os.path.join(ref_dir, 'ref_audio.tsv')
    deg_pcm = os.path.join(deg_dir, 'deg_audio.pcm')
    deg_tsv = os.path.join(deg_dir, 'deg_audio.tsv')

    for path in [ref_pcm, ref_tsv, deg_pcm, deg_tsv]:
        if not os.path.exists(path):
            print(f"错误: 文件不存在 {path}")
            return None

    print(f"加载参考 PCM: {ref_pcm}")
    ref_chunks = load_pcm_chunks(ref_pcm, ref_tsv)
    print(f"  共 {len(ref_chunks)} 帧")

    print(f"加载降质 PCM: {deg_pcm}")
    deg_chunks = load_pcm_chunks(deg_pcm, deg_tsv)
    print(f"  共 {len(deg_chunks)} 帧")

    print("对齐帧...")
    pairs = align_chunks(ref_chunks, deg_chunks)
    print(f"  对齐 {len(pairs)} 对")

    if not pairs:
        print("错误: 无匹配帧，检查 captureMs 时间戳")
        return None

    print("计算 PESQ MOS...")
    scores = compute_pesq_mos(pairs)
    if not scores:
        print("错误: 无有效 PESQ 分数")
        return None

    result = {
        'mos_mean': float(np.mean(scores)),
        'mos_median': float(np.median(scores)),
        'mos_min': float(np.min(scores)),
        'mos_max': float(np.max(scores)),
        'mos_std': float(np.std(scores)),
        'paired_frames': len(pairs),
        'valid_scores': len(scores),
    }

    print(f"\n音频质量:")
    print(f"  PESQ WB MOS: {result['mos_mean']:.3f} (均值)")
    print(f"  中位数: {result['mos_median']:.3f}")
    print(f"  范围: [{result['mos_min']:.3f}, {result['mos_max']:.3f}]")
    print(f"  标准差: {result['mos_std']:.3f}")
    print(f"  有效帧: {result['valid_scores']}/{result['paired_frames']}")
    print(f"  评级: {'达标 (>=3.5)' if result['mos_mean'] >= 3.5 else '未达标 (<3.5)'}")

    return result


if __name__ == '__main__':
    if len(sys.argv) != 3:
        print(f"用法: python {sys.argv[0]} <ref_dir> <deg_dir>")
        sys.exit(1)
    main(sys.argv[1], sys.argv[2])
