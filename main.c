/* GTA: JapanTown - unofficial fan game, PSP homebrew, version 0.1 */
#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspctrl.h>
#include <pspgu.h>
#include <pspgum.h>
#include <pspdebug.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

PSP_MODULE_INFO("JapanTown", 0, 0, 1);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);

#define RGB(r,g,b) (0xff000000u|((unsigned)(b)<<16)|((unsigned)(g)<<8)|(unsigned)(r))
#define PITCH 22.0f          /* one block plus one road */
#define ROAD  6.0f
#define GRID  16
#define WORLD (PITCH*GRID)
#define NCARS 28
#define NCOPS 5
#define NPEDS 60
#define PI 3.14159265f

typedef struct { unsigned int color; float x,y,z; } Vertex;
typedef struct { float x,z,ang,spd; unsigned int color; int alive; } Car;
typedef struct { float x,z,dx,dz; unsigned int color; int down; } Ped;

static unsigned int __attribute__((aligned(16))) list[262144];
static Car cars[NCARS], cops[NCOPS];
static Ped peds[NPEDS];

/* saved progress */
static struct { int money, health, katana, mission; float x,z; } S;

static int driving=-1, wanted=0, swing=0, frame=0, msgTime=0, bustTime=0, coolTime=0;
static float pang=0;
static const char *msg="";

static const char *district[4][2]={{"SHINJUKU","SHIBUYA"},{"AKIHABARA","ASAKUSA"}};
static const char *katanaName[4]={"Fists","Street Katana","Sakura Blade","Neon Edge"};
static const unsigned katanaColor[4]={0,RGB(220,220,230),RGB(255,150,200),RGB(60,255,240)};
static const int katanaPrice[4]={0,300,900,2000};

/* mission targets, in block coordinates */
static const int target[3][2]={{5,3},{11,9},{2,12}};
static const char *brief[4]={
  "Aunt Mei: Ren! Take this envelope to the yellow light.",
  "Jiro: The Kurogane took my car. Drive any car to the light.",
  "Mei: They set you up! Get 2 stars, then lose the police.",
  "Tokyo is quiet... for now. Story continues next version."};
static int stage=0;

static void say(const char *m){ msg=m; msgTime=300; }
static float rnd(float a){ return (rand()%10000)/10000.0f*a; }

static int isKats(int cx,int cz){ return (cx*7+cz*3)%23==5; }
static int isRamen(int cx,int cz){ return (cx*5+cz*11)%19==4 && !isKats(cx,cz); }

/* buildings fill local 8..20 of each cell; roads are local 0..6 */
static int blocked(float x,float z,float r){
  if(x<r||z<r||x>WORLD-r||z>WORLD-r) return 1;
  float lx=fmodf(x,PITCH), lz=fmodf(z,PITCH);
  return lx>8-r && lx<20+r && lz>8-r && lz<20+r;
}

static float dist(float ax,float az,float bx,float bz){
  return sqrtf((ax-bx)*(ax-bx)+(az-bz)*(az-bz));
}

static void placeOnRoad(Car *c){
  int line=rand()%GRID;
  float along=rnd(WORLD-4)+2;
  if(rand()&1){ c->x=along; c->z=line*PITCH+1.6f; c->ang=0; }
  else        { c->z=along; c->x=line*PITCH+4.4f; c->ang=PI/2; }
  c->spd=0.12f+rnd(0.08f);
  c->alive=1;
}

static void initWorld(void){
  static const unsigned paint[5]={RGB(220,40,40),RGB(40,90,220),RGB(240,240,240),RGB(30,30,30),RGB(250,190,0)};
  int i;
  for(i=0;i<NCARS;i++){ placeOnRoad(&cars[i]); cars[i].color=paint[i%5]; }
  for(i=0;i<NCOPS;i++) cops[i].alive=0;
  for(i=0;i<NPEDS;i++){
    Ped *p=&peds[i];
    int cx=rand()%GRID, cz=rand()%GRID, side=rand()&1;
    p->x=cx*PITCH+(side?7.0f:6.5f+rnd(14));
    p->z=cz*PITCH+(side?6.5f+rnd(14):7.0f);
    p->dx=side?0:0.03f; p->dz=side?0.03f:0;
    p->color=RGB(80+rand()%170,80+rand()%170,80+rand()%170);
    p->down=0;
  }
}

static void saveGame(void){
  FILE *f=fopen("save.bin","wb");
  if(!f){ say("Save failed."); return; }
  say(fwrite(&S,sizeof S,1,f)==1?"Game saved.":"Save failed.");
  fclose(f);
}

static void newGame(void){
  S.money=500; S.health=100; S.katana=0; S.mission=0; S.x=3; S.z=3;
  FILE *f=fopen("save.bin","rb");
  if(f){
    if(fread(&S,sizeof S,1,f)!=1 || S.katana<0 || S.katana>3 || S.mission<0 || S.mission>3){
      S.money=500; S.health=100; S.katana=0; S.mission=0; S.x=3; S.z=3;
    }
    fclose(f);
  }
}

static void respawn(const char *why,int fine){
  S.money-=fine; if(S.money<0) S.money=0;
  S.health=100; S.x=3; S.z=3; driving=-1; wanted=0; bustTime=0; stage=0;
  for(int i=0;i<NCOPS;i++) cops[i].alive=0;
  say(why);
}

static void crime(void){ if(wanted<5) wanted++; coolTime=0; }

/* ---------- update ---------- */
static void updatePlayer(SceCtrlData *pad,unsigned pressed){
  float ax=(pad->Lx-128)/128.0f, az=(pad->Ly-128)/128.0f;
  if(fabsf(ax)<0.25f) ax=0;
  if(fabsf(az)<0.25f) az=0;
  if(pad->Buttons&PSP_CTRL_LEFT) ax=-1;
  if(pad->Buttons&PSP_CTRL_RIGHT) ax=1;
  if(pad->Buttons&PSP_CTRL_UP) az=-1;
  if(pad->Buttons&PSP_CTRL_DOWN) az=1;

  if(driving>=0){
    Car *c=&cars[driving];
    if(pad->Buttons&PSP_CTRL_CROSS) c->spd+=0.012f;
    if(pad->Buttons&PSP_CTRL_SQUARE) c->spd-=0.014f;
    c->spd*=0.975f;
    c->ang+=ax*0.06f*(c->spd>0.4f?1.0f:c->spd/0.4f);
    float nx=c->x+cosf(c->ang)*c->spd, nz=c->z+sinf(c->ang)*c->spd;
    if(blocked(nx,nz,0.8f)) c->spd*=-0.3f; else { c->x=nx; c->z=nz; }
    S.x=c->x; S.z=c->z; pang=c->ang;
    for(int i=0;i<NPEDS;i++)
      if(!peds[i].down && fabsf(c->spd)>0.15f && dist(c->x,c->z,peds[i].x,peds[i].z)<1.3f){
        peds[i].down=600; crime();
      }
    if(pressed&PSP_CTRL_TRIANGLE){
      static const float off[4][2]={{0,1.8f},{0,-1.8f},{1.8f,0},{-1.8f,0}};
      for(int i=0;i<4;i++) if(!blocked(c->x+off[i][0],c->z+off[i][1],0.4f)){
        S.x=c->x+off[i][0]; S.z=c->z+off[i][1]; c->spd=0; driving=-1; break;
      }
    }
    return;
  }

  if(ax||az){
    float len=sqrtf(ax*ax+az*az); if(len<1) len=1;
    float vx=ax/len*0.18f, vz=az/len*0.18f;
    if(!blocked(S.x+vx,S.z,0.4f)) S.x+=vx;
    if(!blocked(S.x,S.z+vz,0.4f)) S.z+=vz;
    pang=atan2f(az,ax);
  }
  if(pressed&PSP_CTRL_TRIANGLE){
    for(int i=0;i<NCARS;i++) if(dist(S.x,S.z,cars[i].x,cars[i].z)<2.8f){
      driving=i; cars[i].spd=0; say("X: gas   Square: brake/reverse"); break;
    }
  }
  if((pressed&PSP_CTRL_CIRCLE) && !swing){
    swing=15;
    float reach=1.4f+S.katana*0.4f;
    for(int i=0;i<NPEDS;i++) if(!peds[i].down && dist(S.x,S.z,peds[i].x,peds[i].z)<reach){
      peds[i].down=600; S.money+=20; crime(); break;
    }
  }
  if(pressed&PSP_CTRL_CROSS){
    int cx=(int)(S.x/PITCH), cz=(int)(S.z/PITCH);
    if(dist(S.x,S.z,cx*PITCH+14,cz*PITCH+7)<2.0f){
      if(isKats(cx,cz)){
        if(S.katana>=3) say("KAT'S FOR LESS: You own our best blade!");
        else if(S.money<katanaPrice[S.katana+1]) say("KAT'S FOR LESS: Not enough yen.");
        else { S.money-=katanaPrice[++S.katana]; say("KAT'S FOR LESS: Enjoy your new katana!"); }
      } else if(isRamen(cx,cz)){
        if(S.money<50) say("Ramen is Y50.");
        else { S.money-=50; S.health=100; say("Delicious ramen. Health restored."); }
      }
    }
  }
}

static void updateTraffic(void){
  for(int i=0;i<NCARS;i++){
    Car *c=&cars[i];
    if(i==driving) continue;
    /* cars the player has left stay parked */
    if(c->spd<=0.05f) continue;
    float nx=c->x+cosf(c->ang)*c->spd, nz=c->z+sinf(c->ang)*c->spd;
    if(driving<0 && dist(nx,nz,S.x,S.z)<2.5f) continue;
    if(nx>WORLD-1) nx=1;
    if(nz>WORLD-1) nz=1;
    c->x=nx; c->z=nz;
  }
  for(int i=0;i<NPEDS;i++){
    Ped *p=&peds[i];
    if(p->down){ p->down--; continue; }
    if(blocked(p->x+p->dx*8,p->z+p->dz*8,0.3f)){ p->dx=-p->dx; p->dz=-p->dz; }
    p->x+=p->dx; p->z+=p->dz;
  }
}

static void updatePolice(void){
  int seen=0;
  for(int i=0;i<NCOPS;i++){
    Car *c=&cops[i];
    if(i>=wanted){ c->alive=0; continue; }
    if(!c->alive){
      placeOnRoad(c);
      if(dist(c->x,c->z,S.x,S.z)<30 || dist(c->x,c->z,S.x,S.z)>80){ c->alive=0; continue; }
      c->color=RGB(20,20,30);
    }
    float d=dist(c->x,c->z,S.x,S.z), sp=0.14f+wanted*0.012f;
    if(d>100){ c->alive=0; continue; }
    if(d<30) seen=1;
    float dx=S.x-c->x, dz=S.z-c->z;
    float vx=0,vz=0;
    if(d<14){
      if(d>1.6f){ vx=dx/d*sp; vz=dz/d*sp; }
    } else {
      /* stay on the road grid: turn only where there is a road ahead */
      float lx=fmodf(c->x,PITCH), lz=fmodf(c->z,PITCH);
      int onX=lz<ROAD, onZ=lx<ROAD;
      if(onX && (fabsf(dx)>fabsf(dz) || !onZ)) vx=dx>0?sp:-sp;
      else vz=dz>0?sp:-sp;
    }
    if(!blocked(c->x+vx,c->z,0.6f)) c->x+=vx;
    if(!blocked(c->x,c->z+vz,0.6f)) c->z+=vz;
    if(vx||vz) c->ang=atan2f(vz,vx);
    if(d<2.2f){
      if(frame%20==0) S.health-=driving>=0?2:5;
      if(driving<0 || fabsf(cars[driving].spd)<0.05f) bustTime++;
    }
  }
  if(!wanted) return;
  if(seen) coolTime=0;
  else if(++coolTime>480){ wanted=0; coolTime=0; say("You lost the police."); }
  if(bustTime>180) respawn("BUSTED! You paid a Y200 fine.",200);
  if(S.health<=0) respawn("WASTED! Hospital bill: Y150.",150);
}

static void updateMission(void){
  if(S.mission>=3) return;
  float tx=target[S.mission][0]*PITCH+3, tz=target[S.mission][1]*PITCH+3;
  int done=0;
  if(S.mission==0) done=dist(S.x,S.z,tx,tz)<3;
  if(S.mission==1) done=driving>=0 && dist(S.x,S.z,tx,tz)<3;
  if(S.mission==2){
    if(wanted>=2) stage=1;
    done=stage && !wanted;
  }
  if(done){ S.mission++; stage=0; S.money+=500; say(brief[S.mission]); msgTime=420; }
}

/* ---------- drawing ---------- */
static void box(float cx,float y,float cz,float w,float h,float d,float ang,unsigned color){
  static const unsigned char face[5][4]={{4,5,6,7},{3,2,6,7},{0,1,5,4},{1,2,6,5},{0,3,7,4}};
  static const unsigned char tri[6]={0,1,2,0,2,3};
  static const float shade[5]={1.0f,0.75f,0.55f,0.65f,0.65f};
  float c=cosf(ang), s=sinf(ang), p[8][3];
  for(int i=0;i<8;i++){
    float lx=((i&3)==1||(i&3)==2)?w/2:-w/2;
    float lz=((i&3)>=2)?d/2:-d/2;
    p[i][0]=cx+lx*c-lz*s; p[i][1]=y+(i>=4?h:0); p[i][2]=cz+lx*s+lz*c;
  }
  Vertex *v=(Vertex*)sceGuGetMemory(30*sizeof(Vertex));
  int n=0;
  for(int f=0;f<5;f++){
    unsigned r=(color&255)*shade[f], g=((color>>8)&255)*shade[f], b=((color>>16)&255)*shade[f];
    for(int k=0;k<6;k++,n++){
      const float *q=p[face[f][tri[k]]];
      v[n].color=RGB(r,g,b); v[n].x=q[0]; v[n].y=q[1]; v[n].z=q[2];
    }
  }
  sceGumDrawArray(GU_TRIANGLES,GU_COLOR_8888|GU_VERTEX_32BITF|GU_TRANSFORM_3D,30,0,v);
}

static void flat(float x,float z,float w,float d,float y,unsigned color){
  Vertex *v=(Vertex*)sceGuGetMemory(6*sizeof(Vertex));
  float px[6]={x,x+w,x+w,x,x+w,x}, pz[6]={z,z,z+d,z,z+d,z+d};
  for(int i=0;i<6;i++){ v[i].color=color; v[i].x=px[i]; v[i].y=y; v[i].z=pz[i]; }
  sceGumDrawArray(GU_TRIANGLES,GU_COLOR_8888|GU_VERTEX_32BITF|GU_TRANSFORM_3D,6,0,v);
}

static void drawCity(int night){
  int pcx=(int)(S.x/PITCH), pcz=(int)(S.z/PITCH);
  for(int cz=pcz-2;cz<=pcz+2;cz++) for(int cx=pcx-3;cx<=pcx+3;cx++){
    if(cx<0||cz<0||cx>=GRID||cz>=GRID) continue;
    float x=cx*PITCH, z=cz*PITCH;
    flat(x,z,PITCH,ROAD,0,RGB(55,55,62));
    flat(x,z+ROAD,ROAD,PITCH-ROAD,0,RGB(55,55,62));
    flat(x+ROAD,z+ROAD,16,16,0.01f,RGB(130,128,125));
    for(int k=0;k<4;k++) flat(x+8+k*3.5f,z+2.9f,1.8f,0.2f,0.02f,RGB(230,220,120));

    int d=(cx>=8)+(cz>=8)*2, h=(cx*13+cz*7)%5;
    unsigned wall, neon;
    float height;
    switch(d){
      case 0:  wall=RGB(70,70,110);   neon=(cx+cz)&1?RGB(255,40,180):RGB(40,230,255); height=5+h; break;
      case 1:  wall=RGB(120,140,160); neon=RGB(255,255,255); height=4+h; break;
      case 2:  wall=RGB(100,100,105); neon=RGB(80,255,120);  height=3+h; break;
      default: wall=RGB(150,70,50);   neon=RGB(60,40,40);    height=2+h*0.4f; break;
    }
    if(isKats(cx,cz)){ wall=RGB(40,20,40); neon=RGB(255,0,120); height=3; }
    if(isRamen(cx,cz)){ wall=RGB(190,40,30); neon=RGB(255,230,180); height=3; }
    box(x+14,0,z+14,12,height,12,0,wall);
    box(x+14,height,z+14,12.2f,0.3f,12.2f,0,neon);
    for(int k=0;k<4;k++)   /* windows on the side facing the camera */
      box(x+10+k*2.7f,height*0.45f,z+20,1.4f,1.0f,0.1f,0,night?RGB(255,230,140):RGB(90,130,170));
    if(isKats(cx,cz)||isRamen(cx,cz)){
      box(x+14,1.8f,z+7.9f,5,0.8f,0.3f,0,neon);       /* shop sign */
      flat(x+13,z+6.2f,2,1.6f,0.03f,neon);            /* door mat: press X here */
    }
  }
}

static void drawCar(const Car *c,int police){
  if(dist(c->x,c->z,S.x,S.z)>60) return;
  box(c->x,0.25f,c->z,2.4f,0.6f,1.3f,c->ang,police?RGB(235,235,240):c->color);
  box(c->x-cosf(c->ang)*0.2f,0.85f,c->z-sinf(c->ang)*0.2f,1.2f,0.5f,1.2f,c->ang,police?c->color:RGB(90,120,150));
  if(police) box(c->x,1.35f,c->z,0.3f,0.25f,1.0f,c->ang,(frame/8)&1?RGB(255,0,0):RGB(0,60,255));
}

static void drawPerson(float x,float z,unsigned shirt){
  box(x,0,z,0.35f,0.6f,0.35f,0,RGB(30,30,50));
  box(x,0.6f,z,0.6f,0.7f,0.45f,0,shirt);
  box(x,1.3f,z,0.4f,0.4f,0.4f,0,RGB(240,200,160));
}

/* 2D rectangle for the radar */
static void rect(int x,int y,int w,int h,unsigned color){
  Vertex *v=(Vertex*)sceGuGetMemory(2*sizeof(Vertex));
  v[0].color=v[1].color=color;
  v[0].x=x; v[0].y=y; v[0].z=0; v[1].x=x+w; v[1].y=y+h; v[1].z=0;
  sceGuDrawArray(GU_SPRITES,GU_COLOR_8888|GU_VERTEX_32BITF|GU_TRANSFORM_2D,2,0,v);
}

static void radarDot(float wx,float wz,unsigned color){
  int x=(int)((wx-S.x)*0.6f), y=(int)((wz-S.z)*0.6f);
  if(x<-30) x=-30;
  if(x>30) x=30;
  if(y<-30) y=-30;
  if(y>30) y=30;
  rect(40+x-2,230+y-2,4,4,color);
}

static void drawRadar(void){
  rect(8,198,64,64,RGB(25,35,30));
  int pcx=(int)(S.x/PITCH), pcz=(int)(S.z/PITCH);
  for(int cz=pcz-3;cz<=pcz+3;cz++) for(int cx=pcx-3;cx<=pcx+3;cx++){
    if(cx<0||cz<0||cx>=GRID||cz>=GRID) continue;
    if(isKats(cx,cz)) radarDot(cx*PITCH+14,cz*PITCH+7,RGB(255,0,120));
    if(isRamen(cx,cz)) radarDot(cx*PITCH+14,cz*PITCH+7,RGB(255,140,0));
  }
  for(int i=0;i<NCOPS;i++) if(cops[i].alive) radarDot(cops[i].x,cops[i].z,RGB(60,100,255));
  if(S.mission<2) radarDot(target[S.mission][0]*PITCH+3,target[S.mission][1]*PITCH+3,RGB(255,255,0));
  radarDot(S.x,S.z,RGB(255,255,255));
}

static void render(void){
  int night=(frame/3600)&1;
  sceGuStart(GU_DIRECT,list);
  sceGuClearColor(night?RGB(12,10,35):RGB(120,170,220));
  sceGuClearDepth(0);
  sceGuClear(GU_COLOR_BUFFER_BIT|GU_DEPTH_BUFFER_BIT);
  sceGuEnable(GU_DEPTH_TEST);

  sceGumMatrixMode(GU_PROJECTION); sceGumLoadIdentity();
  sceGumPerspective(55.0f,16.0f/9.0f,1.0f,200.0f);
  sceGumMatrixMode(GU_VIEW); sceGumLoadIdentity();
  ScePspFVector3 eye={S.x,22,S.z+15}, at={S.x,0,S.z}, up={0,1,0};
  sceGumLookAt(&eye,&at,&up);
  sceGumMatrixMode(GU_MODEL); sceGumLoadIdentity();

  drawCity(night);
  for(int i=0;i<NCARS;i++) drawCar(&cars[i],0);
  for(int i=0;i<NCOPS;i++) if(cops[i].alive) drawCar(&cops[i],1);
  for(int i=0;i<NPEDS;i++) if(dist(peds[i].x,peds[i].z,S.x,S.z)<45){
    if(peds[i].down) box(peds[i].x,0,peds[i].z,1.3f,0.25f,0.5f,0,peds[i].color);
    else drawPerson(peds[i].x,peds[i].z,peds[i].color);
  }
  if(driving<0){
    drawPerson(S.x,S.z,RGB(220,30,60));
    if(S.katana){
      float a=pang+(swing?(swing-7)*0.22f:0.9f), r=0.6f+S.katana*0.15f;
      box(S.x+cosf(a)*r,0.9f,S.z+sinf(a)*r,0.9f+S.katana*0.3f,0.1f,0.12f,a,katanaColor[S.katana]);
    }
  }
  if(S.mission<2)
    box(target[S.mission][0]*PITCH+3,0,target[S.mission][1]*PITCH+3,0.8f,5+sinf(frame*0.1f),0.8f,frame*0.05f,RGB(255,230,0));

  sceGuDisable(GU_DEPTH_TEST);
  drawRadar();
  sceGuFinish();
  sceGuSync(0,0);
}

static void hud(void *drawbuf){
  int cx=(int)(S.x/PITCH), cz=(int)(S.z/PITCH);
  char stars[6]="-----";
  for(int i=0;i<wanted;i++) stars[i]='*';
  pspDebugScreenSetOffset((int)drawbuf);
  pspDebugScreenSetTextColor(RGB(255,255,255));
  pspDebugScreenSetXY(0,0);
  pspDebugScreenPrintf("HP %3d  Y%-7d %s",S.health,S.money,katanaName[S.katana]);
  pspDebugScreenSetXY(60,0);
  pspDebugScreenPrintf("%s",stars);
  pspDebugScreenSetXY(0,1);
  pspDebugScreenPrintf("%s",district[cz>=8][cx>=8]);
  if(msgTime){ pspDebugScreenSetXY(1,3); pspDebugScreenPrintf("%.66s",msg); }
  if(driving<0 && dist(S.x,S.z,cx*PITCH+14,cz*PITCH+7)<2.0f){
    pspDebugScreenSetXY(12,31);
    if(isKats(cx,cz)){
      if(S.katana<3) pspDebugScreenPrintf("KAT'S FOR LESS  X: %s Y%d",katanaName[S.katana+1],katanaPrice[S.katana+1]);
      else pspDebugScreenPrintf("KAT'S FOR LESS");
    } else if(isRamen(cx,cz)) pspDebugScreenPrintf("RAMEN  X: eat (Y50)");
  }
}

static int running=1;
static int exitCb(int a,int b,void *c){ (void)a;(void)b;(void)c; running=0; return 0; }
static int cbThread(SceSize a,void *p){
  (void)a;(void)p;
  sceKernelRegisterExitCallback(sceKernelCreateCallback("exit",exitCb,NULL));
  sceKernelSleepThreadCB();
  return 0;
}

int main(void){
  int th=sceKernelCreateThread("cb",cbThread,0x11,0xFA0,0,0);
  if(th>=0) sceKernelStartThread(th,0,0);

  pspDebugScreenInit();
  sceGuInit();
  sceGuStart(GU_DIRECT,list);
  sceGuDrawBuffer(GU_PSM_8888,(void*)0,512);
  sceGuDispBuffer(480,272,(void*)0x88000,512);
  sceGuDepthBuffer((void*)0x110000,512);
  sceGuOffset(2048-240,2048-136);
  sceGuViewport(2048,2048,480,272);
  sceGuDepthRange(65535,0);
  sceGuScissor(0,0,480,272);
  sceGuEnable(GU_SCISSOR_TEST);
  sceGuDepthFunc(GU_GEQUAL);
  sceGuShadeModel(GU_SMOOTH);
  sceGuEnable(GU_CLIP_PLANES);
  sceGuFinish();
  sceGuSync(0,0);
  sceDisplayWaitVblankStart();
  sceGuDisplay(GU_TRUE);

  sceCtrlSetSamplingCycle(0);
  sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);

  SceCtrlData pad;
  unsigned last=0;
  void *drawbuf=(void*)0;
  int title=1;
  newGame();
  initWorld();

  while(running){
    sceCtrlReadBufferPositive(&pad,1);
    unsigned pressed=pad.Buttons&~last;
    last=pad.Buttons;

    if(title){
      if(pressed&PSP_CTRL_START){ title=0; say(brief[S.mission]); msgTime=420; }
    } else {
      frame++;
      if(msgTime) msgTime--;
      if(swing) swing--;
      updatePlayer(&pad,pressed);
      updateTraffic();
      updatePolice();
      updateMission();
      if(pressed&PSP_CTRL_SELECT) saveGame();
    }

    render();
    if(title){
      pspDebugScreenSetOffset((int)drawbuf);
      pspDebugScreenSetXY(24,8);  pspDebugScreenPrintf("G T A :  J A P A N T O W N");
      pspDebugScreenSetXY(27,10); pspDebugScreenPrintf("unofficial fan game");
      pspDebugScreenSetXY(29,22); pspDebugScreenPrintf("PRESS START");
      pspDebugScreenSetXY(8,30);  pspDebugScreenPrintf("Triangle: car   Circle: attack   X: shop/gas   Select: save");
    } else hud(drawbuf);

    sceDisplayWaitVblankStart();
    drawbuf=sceGuSwapBuffers();
  }
  sceGuTerm();
  sceKernelExitGame();
  return 0;
}
