#!/usr/bin/env python3
"""解析 GPT 并和 OPPO A3 (PADT00) 原厂几何比对。

用法:
  ./parse-gpt.py pgpt.bin                 # 解析 pgpt 镜像（MTK 的 pgpt 文件）
  ./parse-gpt.py /dev/mmcblk0             # 直接解析设备（只读）
  ./parse-gpt.py disk-dump.img            # 解析整盘 dump（自动找主/备 GPT）
  ./parse-gpt.py --raw pgpt.bin           # pgpt 是裸分区表项数组（无 header）

输出: 每个分区的 # / 名字 / 起始扇区 / 大小(KiB, MiB) / 类型 GUID，
      并标记与原厂表不一致的项（名字、起始、大小）。
"""
import sys, struct, uuid, os

# 原厂几何（取自设备 lsblk -o NAME,PARTLABEL,SIZE,START，SIZE 单位 KiB）
FACTORY = [
 (1,"boot_para",64,1024),(2,"recovery",2112,65536),(3,"para",133184,512),
 (4,"reserve1",134208,2048),(5,"reserve2",138304,16384),(6,"reserve3",171072,2048),
 (7,"reserve4",175168,16384),(8,"reserve_exp1",207936,2048),(9,"oppo_custom",212032,1024),
 (10,"expdb",214080,20480),(11,"frp",255040,1024),(12,"nvcfg",257088,32768),
 (13,"nvdata",322624,65536),(14,"metadata",453696,32768),(15,"protect1",519232,8192),
 (16,"protect2",535616,10720),(17,"seccfg",557056,8192),(18,"persist",573440,49152),
 (19,"sec1",671744,2048),(20,"proinfo",675840,3072),(21,"md1img",681984,102400),
 (22,"spmfw",886784,1024),(23,"scp1",888832,6144),(24,"scp2",901120,6144),
 (25,"sspm_1",913408,1024),(26,"sspm_2",915456,1024),(27,"cam_vpu1",917504,15360),
 (28,"cam_vpu2",948224,15360),(29,"cam_vpu3",978944,15360),(30,"gz1",1009664,16384),
 (31,"gz2",1042432,16384),(32,"nvram",1075200,65536),(33,"lk",1206272,5120),
 (34,"lk2",1216512,5120),(35,"boot",1226752,32768),(36,"logo",1292288,16384),
 (37,"odmdtbo",1325056,16384),(38,"tee1",1357824,5120),(39,"tee2",1368064,12288),
 (40,"odm",1392640,262144),(41,"vendor",1916928,1359872),(42,"system",4636672,3473408),
 (43,"cache",11583488,442368),(44,"userdata",12468224,8388608),(45,"data",29245440,107455471),
 (46,"otp",244156383,44032),(47,"flashinfo",244244447,16384),
]

def parse_entries(buf, off=1024):
    out=[]
    if len(buf) < off+128*128: return out
    for i in range(128):
        e=buf[off+i*128:off+(i+1)*128]
        if len(e)<128 or e[0:16]==b"\0"*16: continue
        tguid=uuid.UUID(bytes_le=bytes(e[0:16]))
        first,last=struct.unpack_from("<QQ",e,32)
        attrs=struct.unpack_from("<Q",e,48)[0]
        name=e[56:128].decode("utf-16-le","replace").rstrip("\x00")
        out.append(dict(idx=i+1,type=str(tguid),first=first,last=last,attrs=attrs,name=name))
    return out

def load(path, raw=False):
    if os.path.exists(path):
        with open(path,"rb") as f: data=f.read()
    else:
        with open(path,"rb") as f: data=f.read()
    if raw:
        return parse_entries(data,0), "raw"
    # 主 GPT: LBA1 有 "EFI PART"
    if data[512:520]==b"EFI PART":
        return parse_entries(data,1024), "primary@LBA1"
    # 直接就是分区项数组（pgpt 常见形式：512*34 字节之类）
    ents=parse_entries(data,1024)
    if ents: return ents, "primary@512(offset0)"
    return [], "unknown"

def main():
    args=sys.argv[1:]
    raw=False
    if args and args[0]=="--raw": raw=True; args=args[1:]
    if not args:
        print(__doc__); return 1
    ents, how = load(args[0], raw)
    print(f"# 来源: {args[0]}  ({how})  解析到 {len(ents)} 个分区项\n")
    if not ents:
        print("!! 没解析出分区项。如果这是 MTK pgpt 镜像，请试 --raw"); return 2
    fac={n:(s,k) for _,n,s,k in FACTORY}
    print(f"{'#':>3} {'name':<14} {'start':>12} {'sizeKiB':>10} {'sizeMiB':>9}  {'sizeBytes':>13}  备注")
    for e in ents:
        sectors=e["last"]-e["first"]+1
        kib=sectors//2
        note=""
        f=fac.get(e["name"])
        if f:
            if f[0]!=e["first"]: note+=f" ⚠start原厂{f[0]}"
            if f[1]!=kib: note+=f" ⚠size原厂{f[1]}KiB"
        else:
            note=" (原厂表里没有)"
        print(f"{e['idx']:>3} {e['name']:<14} {e['first']:>12} {kib:>10} {kib/1024:>9.1f} {kib*1024:>13}  {note}")
    # 原厂里有但当前表缺少的
    have={e['name'] for e in ents}
    missing=[n for _,n,_,_ in FACTORY if n not in have]
    if missing: print("\n当前表缺少原厂分区: "+", ".join(missing))
    return 0

if __name__=="__main__":
    sys.exit(main())
