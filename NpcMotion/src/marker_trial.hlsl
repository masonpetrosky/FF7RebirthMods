// Development only. One fixed 4K crop of Slate BGRA8 and HDR10 presents.
// SPDX-License-Identifier: MIT
RWByteAddressBuffer g_data : register(u0);
cbuffer Options : register(b0) {
  uint op, width, height, reset;
};

static const uint kMax=16;
static const uint kCurrent=64, kPrevious=512;
static const uint kInput=1024;
uint Pixel(int2 p) { return (p.y*width+p.x)*4; }
uint Output(int2 p) { return kInput+width*height*4+Pixel(p); }
uint Slate(int2 p) { return g_data.Load(kInput+Pixel(p)); }
uint Alpha(int2 p) { return 255-(Slate(p)>>24); }
uint Slot(uint i) { return kCurrent+i*16; }
int2 Anchor(uint i) { return int2(g_data.Load2(Slot(i))); }

void Detect(int2 p) {
  if (any(p<int2(38,40)) || any(p+int2(38,430)>=int2(width,height))) return;
  // Unique top left of a small square, separated by a gap from the diamond.
  if (Alpha(p)<128 || Alpha(p-int2(1,0))>=128 || Alpha(p-int2(0,1))>=128) return;
  if (Alpha(p+int2(1,-1))>=128 || Alpha(p+int2(2,-1))>=128 || Alpha(p+int2(3,-1))>=128) return;
  if (Alpha(p+int2(4,4))<128 || Alpha(p+int2(7,0))>40) return;
  int2 q=p+int2(2,10);
  if (Alpha(q+int2(1,0))>Alpha(q)) q.x++;
  if (Alpha(q-int2(1,0))>Alpha(q)) q.x--;
  if (Alpha(q)<100 || Alpha(q+int2(0,44))<48) return;
  int2 c=q-int2(0,38);
  if (Alpha(c)<200 || Alpha(c+int2(0,26))>48) return;
  [unroll] for (int i=0;i<4;i++) {
    int2 s=int2((i&1)?1:-1,(i&2)?1:-1);
    if (Alpha(c+s*8)<150 || Alpha(c+s*18)>20) return;
  }
  uint i;
  g_data.InterlockedAdd(0,1,i);
  if (i<kMax) g_data.Store4(Slot(i),uint4(c,0,0));
}

void Match(uint i) {
  uint count=g_data.Load(0);
  if (count>kMax || i>=count) return;
  int2 c=Anchor(i);
  for (uint j=0;j<count;j++) {
    int2 gap=abs(c-Anchor(j));
    if (j!=i && gap.x<88 && gap.y<510) return;
  }
  // Reject other UI touching the footprint or an incomplete stem.
  for (int y=-29;y<=447;y++) {
    int edge=y<28?max(4,29-abs(y)):6;
    if (Alpha(c+int2(-edge,y))>12 || Alpha(c+int2(edge,y))>12) return;
  }
  if (Alpha(c+int2(0,447))>12) return;
  uint matches=0;
  int2 delta=0;
  for (uint k=0;k<g_data.Load(4);k++) {
    int2 diff=int2(g_data.Load2(kPrevious+8*k))-c;
    if (dot(float2(diff),float2(diff))<=28*28) { delta=diff; matches++; }
  }
  g_data.Store2(Slot(i)+8,asuint((matches==1?delta:0)+int2(64,64)));
}

float3 Light(float3 pq) {
  float3 v=pow(pq,1.0/78.84375);
  return pow(max(v-0.8359375,0)/(18.8515625-18.6875*v),1.0/0.1593017578125);
}
float3 Code(float3 n) {
  float3 v=pow(max(n,0),0.1593017578125);
  return pow((0.8359375+18.8515625*v)/(1+18.6875*v),78.84375);
}
uint Mix(uint back,uint ui) {
  float3 scene=Light(float3(back&1023,(back>>10)&1023,(back>>20)&1023)/1023);
  float3 rgb=pow(float3((ui>>16)&255,(ui>>8)&255,ui&255)/255,2.2);
  float3 rec2020=mul(float3x3(.6274,.3293,.0433,.0691,.9195,.0114,.0164,.088,.8956),rgb);
  uint3 q=uint3(round(saturate(Code(scene*((ui>>24)/255.0)+rec2020*.0203))*1023));
  return (back&0xc0000000)|q.r|(q.g<<10)|(q.b<<20);
}

[numthreads(16,16,1)]
void Pickup(uint3 id:SV_DispatchThreadID) {
  int2 p=int2(id.xy);
  if (op==0) {
    if (any(p)) return;
    // Keep history only across complete 2x pairs.
    uint count=g_data.Load(0);
    uint n=(reset || g_data.Load(8)!=2 || count>kMax)?0:count;
    for (uint i=0;i<n;i++) g_data.Store2(kPrevious+8*i,asuint(Anchor(i)));
    g_data.Store3(0,uint3(0,n,0));
  } else if (op==1) {
    Detect(p);
    g_data.Store(Output(p),Slate(p));
  } else if (op==2) {
    if (!p.y) Match(p.x);
  } else if (op==3 || op==4) {
    if (op==4 && g_data.Load(8)>=2) return;
    uint i=id.z;
    if (i>=min(kMax,g_data.Load(0))) return;
    int2 shift=int2(g_data.Load2(Slot(i)+8));
    if (shift.x==0) return;
    int2 local=p-int2(32,32);
    if (local.y>=447 || abs(local.x)>=(local.y<28?max(4,29-abs(local.y)):6)) return;
    int2 source=Anchor(i)+local;
    uint ui=Slate(source);
    if (ui==0xff000000) return;
    if (op==3) {
      g_data.Store(Output(source),0xff000000);
    } else {
      int2 offset=g_data.Load(8)==0?int2(round((shift-64)*.5)):int2(0,0);
      int2 dst=source+offset;
      if (all(dst>=0) && all(dst<int2(width,height))) g_data.Store(Output(dst),Mix(g_data.Load(Output(dst)),ui));
    }
  } else if (op==5 && !any(p)) {
    // Diagnostic ticks outside the marker comparison. Bright on the first present after Slate.
    uint phase=g_data.Load(8);
    if (phase>=2) { g_data.Store(8,3); return; }
    uint active=0;
    for (uint i=0;i<min(kMax,g_data.Load(0));i++) active+=(g_data.Load(Slot(i)+8)!=0);
    for (uint y=0;y<5;y++)
      for (uint x=0;x<48;x++)
        g_data.Store(Output(int2(x,y)), (x<6?phase==0:x>=10 && x<10+active*6)?0xe0080200:0xc0000000);
    g_data.Store(Output(int2(48,0)),0xc0000000|g_data.Load(0));
    g_data.Store(Output(int2(49,0)),0xc0000000|active);
    g_data.Store(8,phase+1);
  }
}
