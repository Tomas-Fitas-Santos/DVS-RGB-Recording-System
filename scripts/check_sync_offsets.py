"""Compare candidate RGB/exposure offsets using visual panels and motion timing."""
import argparse
import csv
import json
from pathlib import Path
import struct
import numpy as np
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import accumulate_polarities as ap


def lz4_packets(path, width, height):
    """Restricted fallback for this recorder's LZ4 AEDAT4 EVTS stream."""
    import pyarrow as pa
    codec = pa.Codec("lz4_frame")
    u32 = lambda b, off: struct.unpack_from("<I", b, off)[0]
    with path.open("rb") as f:
        if f.readline() != b"#!AER-DAT4.0\r\n":
            raise ValueError("Not AEDAT4")
        header = f.read(struct.unpack("<I", f.read(4))[0])
        if header[4:8] != b"IOHE" or b"EVTS" not in header or b"LZ4" not in header:
            raise ValueError("Unsupported AEDAT4 header")
        root = u32(header, 0)
        vt = root - struct.unpack_from("<i", header, root)[0]
        # IOHeader dataTablePosition is the second field.
        end = struct.unpack_from("<q", header, root + struct.unpack_from("<H", header, vt+6)[0])[0]
        if not f.tell() < end <= path.stat().st_size:
            raise ValueError("Invalid data table offset")
        dtype = np.dtype({"names":["t","x","y","on"],
                          "formats":["<i8","<u2","<u2","?"],"offsets":[0,8,10,12],"itemsize":16})
        while f.tell() < end:
            sid, size = struct.unpack("<II", f.read(8))
            if size > end-f.tell():
                raise ValueError("Truncated packet")
            data = f.read(size)
            if sid != 0:
                continue
            if data[:5] != b"\x04\x22\x4d\x18\x40":
                raise ValueError("Unsupported LZ4 frame flags")
            # DV uses size-prefixed FlatBuffers. Recover size from first literal,
            # then let Arrow's real LZ4 frame decoder decode the complete packet.
            block_size = u32(data, 7)
            pos = 11
            if not block_size & 0x80000000:
                token = data[pos]
                pos += 1
                literal = token >> 4
                if literal == 15:
                    while data[pos] == 255:
                        literal += 255
                        pos += 1
                    literal += data[pos]
                    pos += 1
                if literal < 4:
                    raise ValueError("Cannot read FlatBuffer size")
            expected = u32(data, pos) + 4
            if not 16 <= expected <= 100_000_000:
                raise ValueError("Invalid decoded packet length")
            decoded = codec.decompress(data, expected, asbytes=True)
            if decoded[8:12] != b"EVTS":
                raise ValueError("Stream 0 is not EVTS")
            root = 4+u32(decoded,4)
            vt = root - struct.unpack_from("<i",decoded,root)[0]
            field = root+struct.unpack_from("<H",decoded,vt+4)[0]
            vector = field+u32(decoded,field)
            count = u32(decoded,vector)
            events = np.frombuffer(decoded,dtype,count=count,offset=vector+4)
            if np.any(events["x"]>=width) or np.any(events["y"]>=height):
                raise ValueError("Invalid decoded event coordinates")
            yield events


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("session",type=Path)
    parser.add_argument("--offsets",type=int,nargs="+",default=[1,2,3])
    parser.add_argument("--examples",type=int,default=6)
    parser.add_argument("--frames",type=int,nargs="+",help="Override automatic motion-based selection")
    parser.add_argument("--event-flip",choices=("horizontal","vertical","both","none"),default="horizontal",
                        help="Reflect event images (default: horizontal/left-right)")
    args = parser.parse_args()
    p = args.session
    metadata = json.loads((p/"session.json").read_text(encoding="utf-8-sig"))
    frames = ap.read_index(p/"rgb.frames.csv","frame_index")
    windows = ap.read_index(p/"rgb.exposures.csv","window_index")
    n = len(frames)
    w,h = int(metadata["rgb_width"]),int(metadata["rgb_height"])
    starts = np.array([int(windows[k]["start_dvx_us"]) for k in sorted(windows)],dtype=np.int64)
    ends = np.array([int(windows[k]["end_dvx_us"]) for k in sorted(windows)],dtype=np.int64)
    centers = starts+(ends-starts)//2
    if list(sorted(frames)) != list(range(n)) or list(sorted(windows)) != list(range(1,len(windows)+1)):
        raise ValueError("Expected consecutive frame/window indices")
    if min(args.offsets)<0 or n+max(args.offsets)>len(windows):
        raise ValueError("Candidate offsets outside available windows")
    print("Selecting motion examples from raw Bayer frames",flush=True)
    raw = np.memmap(p/"rgb.raw",dtype=np.uint8,mode="r",shape=(n,h,w))
    prev = None
    motion=[]
    for frame in raw:
        # Keep all Bayer phases using a 2x2 average on a sparse spatial grid.
        sample = sum(frame[dy::8,dx::8].astype(np.float32) for dy in (0,1) for dx in (0,1))/4
        sample = np.log1p(sample)
        if prev is not None:
            motion.append(float(np.mean(np.abs(sample-prev))))
        prev=sample
    motion=np.asarray(motion)
    if args.frames is not None:
        chosen=sorted(set(args.frames))
        if min(chosen)<0 or max(chosen)>=n:
            raise ValueError("Frame index outside RGB recording")
    else:
        strength=(motion[:-1]+motion[1:])/2
        chosen=[]
        for i in np.argsort(strength)[::-1]+1:
            if all(abs(int(i)-j)>=40 for j in chosen):
                chosen.append(int(i))
                if len(chosen)>=args.examples: break
        chosen.sort()
    print("Frames:",chosen,flush=True)
    try:
        ew,eh,packets=ap.read_packets(p/"events.aedat4")
        print("Using aedat decoder",flush=True)
    except ValueError as exc:
        if "Install the AEDAT4 reader" not in str(exc):
            raise
        # DVXplorer dimensions for this recorder; fallback checks all coordinates.
        ew,eh=640,480
        packets=lz4_packets(p/"events.aedat4",ew,eh)
        print("Using Arrow LZ4 fallback",flush=True)
    selected=sorted({f+1+o for f in chosen for o in args.offsets})
    images={k:np.zeros((eh,ew,3),np.uint8) for k in selected}
    counts={k:[0,0] for k in selected}
    cdf=np.zeros(len(centers),np.int64)
    total=0
    previous=None
    for events in packets:
        if not len(events): continue
        t=events["t"]
        if (previous is not None and t[0]<previous) or np.any(t[1:]<t[:-1]):
            raise ValueError("Nonmonotonic event timestamps")
        previous=t[-1]
        total+=len(t)
        cdf+=np.searchsorted(t,centers,side="left")
        for k in selected:
            if ends[k-1]<=t[0] or starts[k-1]>t[-1]: continue
            lo,hi=np.searchsorted(t,[starts[k-1],ends[k-1]],side="left")
            if hi>lo:
                a,b=ap.add_events(images[k],events[lo:hi])
                counts[k][0]+=a;counts[k][1]+=b
    if total!=int(metadata["event_count"]):
        raise ValueError(f"Decoded count {total} differs from metadata {metadata['event_count']}")
    print(f"Verified total events: {total:,}",flush=True)
    out=p/"sync_offset_comparison"
    out.mkdir(exist_ok=True)
    scores={}
    signals={}
    for o in args.offsets:
        signal=np.diff(cdf[o:o+n])
        signals[o]=signal
        scores[o]=float(np.corrcoef(motion,signal)[0,1])
        print(f"Offset {o}: Pearson r = {scores[o]:.4f}",flush=True)
    with (out/"motion_correlation.csv").open("w",newline="") as file:
        writer=csv.writer(file)
        writer.writerow(["frame_index","rgb_log_difference"]+[f"events_offset_{o}" for o in args.offsets])
        writer.writerows(zip(range(n-1),motion,*[signals[o] for o in args.offsets]))
    (out/"scores.json").write_text(json.dumps({"decoded_events":total,"selected_frames":chosen,
                      "pearson_r":scores,"event_flip":args.event_flip,"note":"Exploratory temporal correlation, not proof of synchronization."},indent=2))
    fig,ax=plt.subplots(figsize=(12,3.8))
    def standardize(x): return (x-x.mean())/max(x.std(),1e-12)
    ax.plot(standardize(motion),label="RGB log difference",linewidth=1.5,color="black")
    for o in args.offsets:
        ax.plot(standardize(signals[o]),label=f"Offset {o} (r={scores[o]:.3f})",linewidth=.9,alpha=.8)
    ax.set(xlabel="RGB frame pair start index",ylabel="Normalized motion / event count")
    ax.legend(ncol=2);fig.tight_layout()
    fig.savefig(out/"motion_correlation.png",dpi=180);plt.close(fig)
    with (p/"rgb.raw").open("rb") as f:
        for index in chosen:
            rgb=ap.read_rgb(f,frames[index],metadata)
            fig,axes=plt.subplots(1,len(args.offsets)+1,figsize=(15,4))
            axes[0].imshow(rgb);axes[0].set_title(f"RGB frame {index}")
            for ax,o in zip(axes[1:],args.offsets):
                k=index+1+o
                ax.imshow(ap.orient_events(images[k], args.event_flip),interpolation="nearest")
                ax.set_title(f"Offset {o} | window {k}\n{sum(counts[k]):,} events")
            for ax in axes: ax.axis("off")
            fig.tight_layout();fig.savefig(out/f"frame_{index:04d}_offsets.png",dpi=180);plt.close(fig)
    print("Saved to",out)


if __name__=="__main__":
    main()
