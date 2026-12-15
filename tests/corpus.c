typedef unsigned long long u64; typedef long long i64; typedef unsigned u32;
struct big { int a[40]; double d; };
volatile int sink; volatile double dsink;
int sw_dense(int x){ switch(x){case 0:return 11;case 1:return 22;case 2:return 33;case 3:return 44;case 4:return 55;case 5:return 66;case 6:return 77;default:return -1;} }
int sw_sparse(int x){ switch(x){case 1:return 5;case 10:return 6;case 11:return 7;case 12:return 8;case 100:return 9;case 101:return 1;case 7:return 2;default:return 0;} }
double fmath(double a,double b,float c){ double r=a*b+c; r=r/(a+1.0); if(r>b) r=-r; return r*r - (double)(int)r; }
float fconv(int a,unsigned b,long long c){ return (float)a+(float)b+(float)c; }
u64 mul64(u64 a,u64 b){ return a*b + (a>>3) - (b<<5); }
i64 div64(i64 a,i64 b){ return a/b + a%b; }
void copybig(struct big*d,const struct big*s){ *d=*s; }
void clearbig(struct big*d){ __builtin_memset(d,0,sizeof(*d)); }
int strl(const char*s){ int n=0; while(*s++) n++; return n; }
int bits(u32 x){ int c=0; while(x){ c+=x&1; x>>=1; } return c ^ (x<<3) ^ (x>>7) ^ (int)(x*2654435761u); }
int cmpx(int*p,int n){ int s=0; for(int i=0;i<n;i++){ if(p[i]<0) s-=p[i]; else if(p[i]>100) s+=p[i]*3; else s^=p[i]; } return s; }
short sh(short*p,char*q,unsigned char*r){ return p[0]+q[1]+r[2]+(short)(q[3]*r[4]); }
int tern(int a,int b,int c){ return a?b:c; }
int indirect(int(*fp)(int),int x){ return fp(x)+fp(x+1); }
int vt(int** o,int i){ return ((int(*)(void*,int))(o[0][i]))(o,i); }
int gather(int*t,int i,int j){ return t[i*4+j*8+3] + t[(i<<2)+7]; }
long long lsh(long long a,int n){ return (a<<n) ^ (a>>n) ^ ((unsigned long long)a>>(n+1)); }
double fcmp(double a,double b){ return a<b ? a : (a==b ? 0.0 : b); }
int fabsi(double a){ return (int)(a<0?-a:a); }
double fsq(double a){ return __builtin_sqrt(a); }
int manyargs(int a,int b,int c,int d,int e,int f,int g,int h){ return a+b*c-d/e+f%g+h; }
void loopx(int*a,int n){ for(int i=0;i<n;i++) a[i]=a[i]*3+1; }
int sel(int a){ return a<5?a*7:a>20?a-3:a|8; }
char cc(char a){ return a+1; }
float fdotf(float*a,float*b,int n){ float s=0; for(int i=0;i<n;i++) s+=a[i]*b[i]; return s; }
double fpoly(double x){ return ((x*3.0 + 2.0)*x - 7.5)*x + 1.0/(x+10.0); }
int ftrunc(float x){ return (int)x; }
int fround2(double x){ return (int)(x + 0.5); }
double fsubs(double a,double b,double c){ return (a-b)/(b-c) - (c-a)*(a-b); }
float fmin3(float a,float b,float c){ float m=a; if(b<m) m=b; if(c<m) m=c; return m; }
double fnegabs(double x){ return x<0 ? x : -x; }
double fsel(double a,double b,int w){ return w ? a*b : a-b; }
long long f2ll(double x){ return (long long)x; }
float i2f(int a,short b){ return (float)a*(float)b; }
unsigned fenvt(double x, unsigned* out){
    unsigned short env[14]; volatile double r = x * 2.0; (void)r;
    __asm__ volatile("fnstenv %0" : "=m"(env));
    unsigned fcw = env[0], fsw = env[2];
    env[0] = (unsigned short)(fcw ^ 0x0400u);                 /* flip a rounding-control bit and load it back */
    __asm__ volatile("fldenv %0" :: "m"(env));
    unsigned short cw2; __asm__ volatile("fnstcw %0" : "=m"(cw2));
    env[0] = (unsigned short)fcw; __asm__ volatile("fldenv %0" :: "m"(env));
    out[0] = fcw; out[1] = fsw & 0x7f00u; out[2] = cw2;
    return fcw ^ cw2;
}
