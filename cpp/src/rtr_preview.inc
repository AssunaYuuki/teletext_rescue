// Partial GIF87a decoder for the two measured RTR interlaced pictures.
// Landmarks are positions, never image samples. Read the palette and LZW
// strings from this reception, leaving missing codes out of the dictionary.
#include "rtr_positions.inc"

namespace {
using RGB = std::array<double,3>;
struct Markers {
    int size, height;
    const int (*scan)[17];
    std::array<uint8_t,9> palette;
};
constexpr Markers pictures[] = {
    {215954, int(std::size(scanA)), scanA, {0x18,0x80,0x90,0x7c,0x48,0x48,0x30,0x88,0x94}},
    {287446, int(std::size(scanB)), scanB, {0x58,0x14,0x40,0x90,0xcc,0xac,0x88,0x0c,0x38}}
};
const Markers* profile(const Bytes& b,const Bytes& received)
{
    if (b.size()<794 || std::memcmp(b.data(),"GIF87a",6)) return nullptr;
    for (auto& p:pictures) {
        int yes=0,no=0;
        for (int j=0;j<9;++j) if (received[15+j]) {
            if (b[15+j]==p.palette[j]) ++yes; else ++no;
        }
        if (yes>=6 && no<=1 && b[786]==19 && b[787]==3 && b[788]==(p.height&255)) return &p;
    }
    return nullptr;
}

bool gifPreview(const std::string& path,const Bytes& b,const Bytes& mask,const Markers& p)
{
    int end=int(b.size())-2, markers=0;
    for (int k=792;k<end;k+=256) if (mask[k] && b[k]==255) ++markers;
    if (markers<150 || int(b.size())!=p.size) return false;
    Bytes stream,valid;
    for (int k=793;k<end;++k) if ((k-792)%256) {
        stream.push_back(b[k]);valid.push_back(mask[k]);
    }
    std::vector<int> first;
    std::vector<double> adj(256*256);
    int pos=9, prev=-1, recovered=0;
    while (pos+9<=int(stream.size()*8)) {
        int base=int(first.size());
        for (int i=0;i<3839;++i) {
            int width=i<255?9:i<767?10:i<1791?11:12;
            if (pos+width>int(stream.size()*8)) {pos=int(stream.size()*8);break;}
            int code=0;bool ok=true;
            for (int j=0;j<width;++j,++pos) {
                if (!valid[pos/8]) ok=false;
                code|=((stream[pos/8]>>(pos%8))&1)<<j;
            }
            int c=-1;
            if (ok && code<256) c=code;
            if (ok && code>=258 && code<258+i) c=first[base+code-258];
            first.push_back(c);
            if (c>=0) {
                ++recovered;
                if (prev>=0 && prev!=c) {
                    adj[prev*256+c]++;adj[c*256+prev]++;
                }
            }
            prev=c;
        }
        pos+=12;
    }
    if (recovered<10000) return false;
    // Infer absent palette channels from neighbouring color indices.
    RGB pal[256]{};
    for (int c=0;c<256;++c) for (int d=0;d<3;++d) {
        int k=13+c*3+d;pal[c][d]=mask[k]?b[k]:84;
    }
    for (int i=0;i<256;++i) for (int j=0;j<256;++j) {
        double dist=0;
        for (int d=0;d<3;++d) if (mask[13+i*3+d] && mask[13+j*3+d]) {
            double q=pal[i][d]-pal[j][d];dist+=q*q;
        }
        adj[i*256+j]=.002+adj[i*256+j]/std::pow(1+dist/1800,.75);
    }
    for (int iter=0;iter<14;++iter) for (int i=0;i<256;++i) for (int d=0;d<3;++d)
        if (!mask[13+3*i+d]) {
            double v=0,w=0;
            for (int j=0;j<256;++j) {double t=adj[i*256+j];v+=pal[j][d]*t;w+=t;}
            pal[i][d]=v/w;
        }
    // Interpolate short gaps only. Do not bridge long missing sections.
    std::vector<RGB> samples(first.size(),RGB{34,39,48});
    int last=-1;
    for (int i=0;i<int(first.size());++i) if (first[i]>=0) {
        samples[i]=pal[first[i]];
        if (last>=0 && i-last<=110)
            for (int j=last+1;j<i;++j) for (int d=0;d<3;++d)
                samples[j][d]=((i-j)*samples[last][d]+(j-last)*samples[i][d])/(i-last);
        last=i;
    }
    Image im(787,p.height);
    for (int y=0;y<p.height;++y) for (int x=0;x<787;++x) {
        int j=x*16/787;double t=x*16./787-j;
        RGB color{};
        for (int dy=-2;dy<=2;++dy) {
            auto line=p.scan[std::clamp(y+dy,0,p.height-1)];
            int k=std::clamp(int(line[j]*(1-t)+line[j+1]*t),0,int(samples.size())-1);
            double w=dy==0?.4:std::abs(dy)==1?.24:.06;
            for (int c=0;c<3;++c) color[c]+=w*samples[k][c];
        }
        im.set(x,y,(int(color[0])<<16)|(int(color[1])<<8)|int(color[2]));
    }
    png_save(path+".png",im);
    return true;
}
} // namespace
