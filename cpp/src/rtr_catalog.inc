// Partial, read-only UC2 catalogue inspection. Default trees and the DOS
// directory layout follow github.com/klauspost/uc2 docs/format.md §§3,4,6.
// Never expand a missing match, extract a path or run an archive member.
namespace {
std::string codeBits(int value,int width)
{
    std::string bits;
    for (int j=width-1;j>=0;--j) bits+=((value>>j)&1)?'1':'0';
    return bits;
}
std::string ucLiteral(int c)
{
    if (c==32) return codeBits(34,7);
    if (c>=33 && c<=127 && c!=46 && c!=58 && c!=92)
        return codeBits(100+c-33-(c>46)-(c>58)-(c>92),8);
    return {};
}
std::string ucBits(const Bytes& b,const Bytes& mask,int pos,int n)
{
    std::string s;
    for (int j=0;j<n && pos+(j^1)<int(b.size());++j) {
        int off=pos+(j^1);
        s+=mask[off]?codeBits(b[off],8):"????????";
    }
    return s;
}
int ucRead(const Bytes& b,const Bytes& mask,int pos,int count)
{
    if (pos<0 || pos+count>int(b.size())) return -1;
    unsigned v=0;
    for (int j=0;j<count;++j) {
        if (!mask[pos+j]) return -1;
        v|=unsigned(b[pos+j])<<(8*j);
    }
    return v<0x80000000u?int(v):-1;
}
bool ucCatalog(const Bytes& b,const Bytes& m,std::vector<std::string>& info)
{
    int n=int(b.size());
    if (n<40) return false;
    bool sig=!std::memcmp(b.data(),"UC2\x1a",4);
    int off=ucRead(b,m,17,4), ver=ucRead(b,m,24,2);
    bool layout=(n-13)%514==0 && n<200*514+13;
    int pad=(n-13)/514*512-512;
    bool secondary=layout && ucRead(b,m,13,4)==1 && off>=29 && off+int64_t(10)<pad &&
                   (ver==200 || ver==202 || ver==203);
    if (!sig && !secondary) return false;
    int length=ucRead(b,m,4,4);
    if (sig && layout && off==-1 && length>29 && length<pad &&
        ucRead(b,m,8,4)==length+0x01b2c3d4) {
        // An intact end marker can locate a CDIR whose pointer was lost.
        int end=length+13;
        const std::string eob="11111101111010000000010000";
        int candidate=-1;
        for (int base=end-24;base>=std::max(29,end-2048);base-=2) {
            const uint8_t hdr[]={0,0,0,0,3,0,1,0,0,0};
            int seen=0;bool good=true;
            for (int j=0;j<10;++j) if (m[base+j]) {
                ++seen;if (b[base+j]!=hdr[j]) good=false;
            }
            if (!good || seen<3) continue;
            auto bits=ucBits(b,m,base+10,end-base-10);
            size_t marker=bits.find(eob);
            if (marker==std::string::npos || (marker+27+15)/16*16!=bits.size()) continue;
            // The first entry of a root file starts with the default tree.
            const std::string lead="1011000111000010000010100010";
            for (size_t j=0;j<lead.size();++j) if (bits[j]!='?' && bits[j]!=lead[j]) good=false;
            if (good) {if (candidate!=-1) {candidate=-1;break;} candidate=base;}
        }
        off=candidate;
    }
    info.push_back(sig?"UC2 signature present.":"Probable UC2 (partial secondary header and recovery layout).");
    if (off<29 || int64_t(off)+10>=n) return true;
    info.push_back(fmt("Directory offset %d. Partial names only, no files extracted.",off));
    auto s=ucBits(b,m,off+10,192);
    if (s.size()<180) return true;
    std::string ext;
    for (std::string type:{"BMP","JPG","GIF","TXT"}) {
        std::string key=ucLiteral(type[2])+ucLiteral(type[1])+ucLiteral(type[0])+codeBits(397,9);
        auto at=s.find(key,265);
        if (at!=std::string::npos) {ext=type;info.push_back("Master extension key: "+type);}
    }
    // A file record starts with type, parent, attributes, DOS time/date.
    // Accept only a contiguous run of fully known FCB characters.
    const std::string chars="ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_ ";
    std::string name;
    for (int begin=60;begin<=92;++begin) {
        int pos=begin;std::string text;
        while (pos<155 && text.size()<11) {
            bool ok=false;
            for (char c:chars) {
                auto bits=ucLiteral(c);
                if (s.compare(pos,bits.size(),bits)==0) {
                    text+=c;pos+=int(bits.size());ok=true;break;
                }
            }
            if (!ok) break;
        }
        if (text.size()<5 || text.size()<=name.size()) continue;
        if (begin>68 && (pos<143 || s.compare(pos,10,codeBits(966,10)))) continue;
        if (begin<=68 && text.front()==' ') continue;
        name=text;
    }
    if (!name.empty()) {
        std::string shown=name;
        if (name.size()>=3 && !ext.empty() && name.substr(name.size()-3)==ext)
            shown="..."+name.substr(0,name.size()-3)+"."+ext;
        info.push_back("FCB fragment: "+shown);
        // Matched record layout: volume 1, offset, 9-byte copy at distance
        // 47, time literal, 7-byte copy at distance 47 and two digits.
        const std::string same9="010011011110110", same7="010011011110100";
        if (name.size()>=6 && name.find_first_not_of("0123456789")>=6 &&
            s.compare(293,15,same9)==0 && s.compare(318,15,same7)==0) {
            std::string tail;
            for (int j:{333,341}) for (char c='0';c<='9';++c)
                if (s.compare(j,8,ucLiteral(c))==0) tail+=c;
            if (tail.size()==2 && !ext.empty())
                info.push_back("Likely names (shared prefix): "+name.substr(0,6)+"."+ext+" / "+name.substr(0,4)+tail+"."+ext);
        }
    }
    return true;
}
void bulletin(const Bytes& data,const Bytes& mask,std::vector<std::string>& lines)
{
    if (data.size()<153 || data.size()>16384 || ucRead(data,mask,18,4)!=int(data.size())-128 ||
        ucRead(data,mask,128,2)!=0x0a0d) return;
    std::string t;
    for (size_t k=128;k<data.size();++k) {
        if (!mask[k]) {if (k==128 || mask[k-1]) t+=" [...] ";continue;}
        uint8_t x=data[k];
        if (x=='\n') {if (!t.empty()) lines.push_back(t);t.clear();}
        else if (x>=32 && x<127) t+=char(x);
        else if (x>=128 && x<176) t.append(&"АБВГДЕЖЗИЙКЛМНОПРСТУФХЦЧШЩЪЫЬЭЮЯабвгдежзийклмноп"[2*(x-128)],2);
        else if (x>=224 && x<=241) t.append(&"рстуфхцчшщъыьэюяЁё"[2*(x-224)],2);
    }
    if (!t.empty()) lines.push_back(t);
}
} // namespace
