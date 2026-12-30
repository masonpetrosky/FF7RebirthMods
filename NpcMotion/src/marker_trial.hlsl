// Development trial for 16:9 Slate BGRA8 and HDR10 presents.
// SPDX-License-Identifier: MIT
RWByteAddressBuffer g_data : register(u0);
cbuffer Options : register(b0) {
  uint op, width, height, reset, requested;
};

// Header words are count, previous count, presents, last cadence and stable cadence.
// Each candidate holds an anchor and (after resolution) its biased displacement.
static const uint kMax=16;
static const uint kCurrent=64, kPrevious=512, kMatches=768;
static const uint kPeers=320, kEnds=384, kRejected=464;
static const uint kInput=1024;
uint Pixel(int2 p) { return (p.y*width+p.x)*4; }
uint Output(int2 p) { return kInput+width*height*4+Pixel(p); }
uint Slate(int2 p) { return g_data.Load(kInput+Pixel(p)); }
// The perimeter may leave the image. Never sample the adjacent scanline.
uint Alpha(int2 p) {
  if (uint(p.x)>=width || uint(p.y)>=height) return 0;
  return 255-(Slate(p)>>24);
}
uint Slot(uint i) { return kCurrent+i*16; }
int2 Anchor(uint i) { return int2(g_data.Load2(Slot(i))); }
int Scale(int n) { return (n*int(height)+1080)/2160; }
int Edge(int y) { return y<Scale(28)?max(Scale(4),Scale(29)-abs(y)):Scale(6); }
bool Inside(int2 d) {
  return d.y>=-Scale(29) && d.y<Scale(447) && abs(d.x)<Edge(d.y);
}

void Detect(int2 p) {
  // Require the inner diamond taps below even when the outer tip is clipped.
  if (p.y<Scale(60) || p.y+Scale(56)>=int(height)) return;
  if (Alpha(p)<128 || Alpha(p-int2(1,0))>=128 || Alpha(p-int2(0,1))>=128) return;
  for (int x=1;x<=Scale(3);x++) if (Alpha(p+int2(x,-1))>=128) return;
  if (Alpha(p+2*Scale(2))<128 || Alpha(p+int2(Scale(7),0))>40) return;
  int2 q=p+int2(Scale(2),Scale(10));
  if (Alpha(q+int2(1,0))>Alpha(q)) q.x++;
  if (Alpha(q-int2(1,0))>Alpha(q)) q.x--;
  if (Alpha(q)<100 || Alpha(q+int2(0,Scale(44)))<48) return;
  int2 c=q-int2(0,Scale(38));
  if (Alpha(c)<200 || Alpha(c+int2(0,Scale(26)))>48) return;
  // A neighbouring diamond can cover one side. Require a clean opposite side.
  uint blocked=0;
  [unroll] for (int i=0;i<4;i++) {
    int2 s=int2((i&1)?1:-1,(i&2)?1:-1);
    if (Alpha(c+s*Scale(8))<150) return;
    if (Alpha(c+s*Scale(18))>20) blocked|=1u<<(i&1);
  }
  if (blocked==3) return;
  uint i;
  g_data.InterlockedAdd(0,1,i);
  if (i<kMax) {
    g_data.Store4(Slot(i),uint4(c,0,0));
    g_data.Store4(kMatches+16*i,uint4(0,0,0,blocked));
  }
}

void Match(uint i) {
  uint count=g_data.Load(0);
  if (count>kMax || i>=count || !g_data.Load(16)) return;
  int2 c=Anchor(i);
  uint peer=kMax;
  for (uint j=0;j<count;j++) {
    int2 gap=abs(c-Anchor(j));
    // Only overlapping source footprints need a common motion and writer.
    if (j!=i && gap.x<2*Scale(29) && gap.y<Scale(536)) {
      if (peer!=kMax || gap.x<Scale(14)) return;
      peer=j;
    }
  }
  uint blocked=g_data.Load(kMatches+16*i+12);
  if (blocked && peer==kMax) return;
  int2 other=peer==kMax?int2(-1000,-1000):Anchor(peer);
  if (blocked && blocked!=(other.x<c.x?1u:2u)) return;
  // Check the boundary of the union. A second pickup may cross the first outline.
  int end=min(Scale(447),int(height)-1-c.y);
  int last=Scale(40);
  for (int y=-Scale(29);y<=end;y++) {
    // Stop at the first long transparent gap. Leave detached HUD pixels below the stem alone.
    if (y>Scale(40)) {
      if (Alpha(c+int2(0,y))>0) last=y;
      if (y-last>Scale(10)) { end=y; break; }
    }
    int edge=Edge(y);
    int2 a=c+int2(-edge,y), b=c+int2(edge,y);
    if ((Alpha(a)>12 && !Inside(a-other)) || (Alpha(b)>12 && !Inside(b-other))) return;
  }
  for (int x=-Scale(6);x<=Scale(6);x++) if (Alpha(c+int2(x,end))>12) return;

  g_data.Store(kEnds+4*i,end);

  // Reciprocal nearest neighbours keep both caps attached to the same stem.
  int best=Scale(28)*Scale(28)+1;
  int2 delta=0;
  uint hit=kMax;
  for (uint k=0;k<g_data.Load(4);k++) {
    int2 diff=int2(g_data.Load2(kPrevious+8*k))-c;
    int d=dot(diff,diff);
    if (d<best) { best=d; delta=diff; hit=k; }
    else if (d==best) hit=kMax;
  }
  if (hit==kMax) return;
  for (uint j=0;j<count;j++) {
    int2 d=c+delta-Anchor(j);
    if (j!=i && dot(d,d)<=best) return;
  }
  g_data.Store4(kMatches+16*i,uint4(delta+64,peer,0));
}

void Resolve(uint i) {
  if (i>=min(g_data.Load(0),kMax)) return;
  uint3 m=g_data.Load3(kMatches+16*i);
  if (!m.x) return;
  if (m.z!=kMax) {
    uint3 other=g_data.Load3(kMatches+16*m.z);
    if (!other.x || other.z!=i || any(abs(int2(m.xy)-int2(other.xy))>2)) return;
    m.xy=(m.xy+other.xy+1)/2;
  }
  g_data.Store2(Slot(i)+8,m.xy);
  g_data.Store(kPeers+4*i,m.z);
}

// A pair of disjoint sources can still translate onto the same output.
// Test the resolved (including shared) motions at every generated phase.
// Run once per anchor. Each side rejects its own group on a conflict.
void CheckPaths(uint i, int2 shift, uint cadence) {
  uint peer=g_data.Load(kPeers+4*i);
  for (uint j=0;j<min(kMax,g_data.Load(0));j++) {
    if (j==i || j==peer) continue;
    int2 other=int2(g_data.Load2(Slot(j)+8));
    if (!other.x) continue;
    int2 gap=Anchor(i)-Anchor(j);
    if (abs(gap.y)>=Scale(536)) continue;
    for (uint k=1;k<cadence;k++) {
      float t=float(k)/cadence;
      int dx=gap.x+int(round((shift.x-64)*t))-int(round((other.x-64)*t));
      if (abs(dx)<2*Scale(29)) {
        g_data.InterlockedOr(kRejected,(1u<<i)|(1u<<peer));
        return;
      }
    }
  }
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
    // Driver overrides can differ from the request. Require two equal
    // completed batches before extracting anything.
    uint last=reset?0:g_data.Load(8);
    uint cadence=last>=2 && last<=6 && last==g_data.Load(12)?last:0;
    // If actual groups tracked the accepted setting, keep extraction
    // continuous. Handing it back for one group loses the first generated
    // pictures because the previous Slate input had no markers.
    uint old=g_data.Load(20);
    if (!reset && old>=2 && last==old && g_data.Load(16)==old && requested>=2 && requested<=6)
      cadence=requested;
    g_data.Store3(12,uint3(last,cadence,requested));
    uint count=g_data.Load(0);
    uint n=(!cadence || count>kMax)?0:count;
    for (uint i=0;i<n;i++) g_data.Store2(kPrevious+8*i,asuint(Anchor(i)));
    g_data.Store3(0,uint3(0,n,0));
    g_data.Store(kRejected,0);
  } else if (op==1) {
    if (p.y>=int(height)) return;
    uint ui=Slate(p);
    if ((ui>>24)<128) Detect(p);
    g_data.Store(Output(p),ui);
  } else if (op==2) {
    if (!p.y) Match(p.x);
  } else if (op==6) {
    if (!p.y) Resolve(p.x);
  } else if (op==3 || op==4 || op==7) {
    uint cadence=g_data.Load(16), phase=g_data.Load(8);
    if (!cadence || phase>=cadence) return;
    uint i=id.z;
    if (i>=min(kMax,g_data.Load(0))) return;
    int2 shift=int2(g_data.Load2(Slot(i)+8));
    if (shift.x==0) return;
    if (op==7 && !any(p)) CheckPaths(i,shift,cadence);
    int2 local=p-int2(32,32);
    if (!Inside(local) || local.y>=int(g_data.Load(kEnds+4*i))) return;
    int2 source=Anchor(i)+local;
    if (uint(source.x)>=width || uint(source.y)>=height) return;
    // One writer per pixel in the shared part of the pair.
    uint peer=g_data.Load(kPeers+4*i);
    int2 other=peer==kMax?int2(-1000,-1000):Anchor(peer);
    if (peer<i && Inside(source-other) && source.y-other.y<int(g_data.Load(kEnds+4*peer))) return;
    uint ui=Slate(source);
    if (ui==0xff000000) return;
    uint mask=(1u<<i)|(1u<<peer);
    if (op==7) {
      if (all(shift==64)) return;
      for(uint k=1;k<cadence;k++) {
        int2 dst=source+int2(round((shift-64)*(float(k)/cadence)));
        if (uint(dst.y)>=height) {
          g_data.InterlockedOr(kRejected,mask);
          return;
        }
        if (uint(dst.x)>=width) continue;
        // The perimeter check tolerates faint anti-aliasing. A one-pixel
        // movement across the same fringe must not turn extraction off.
        if (Alpha(dst)<=12) continue;
        if (Inside(dst-Anchor(i)) && dst.y-Anchor(i).y<int(g_data.Load(kEnds+4*i))) continue;
        if (Inside(dst-other) && dst.y-other.y<int(g_data.Load(kEnds+4*peer))) continue;
        g_data.InterlockedOr(kRejected,mask);
        return;
      }
      return;
    }
    if (g_data.Load(kRejected)&(1u<<i)) return;
    if (op==3) {
      g_data.Store(Output(source),0xff000000);
    } else {
      int2 offset=int2(round((shift-64)*(float(cadence-1-phase)/cadence)));
      int2 dst=source+offset;
      if (all(dst>=0) && all(dst<int2(width,height))) g_data.Store(Output(dst),Mix(g_data.Load(Output(dst)),ui));
    }
  } else if (op==5 && !any(p)) {
    uint phase=g_data.Load(8);
    g_data.Store(8,min(phase+1,7u));
    // Development capture metadata in the first four HDR10 pixels.
    if (phase>=g_data.Load(16)) return;
    uint active=0;
    for (uint i=0;i<min(kMax,g_data.Load(0));i++) active+=(g_data.Load(Slot(i)+8)!=0 && !(g_data.Load(kRejected)&(1u<<i)));
    g_data.Store4(Output(int2(0,0)),0xc0000000|uint4(phase,g_data.Load(16),g_data.Load(0),active));
  }
}
