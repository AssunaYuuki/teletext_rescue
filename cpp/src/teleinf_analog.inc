// Secondary reader for the cropped 27 MHz SAA713x signal. It only runs in
// a short burst following a real P marker. Compare the blurred waveform of
// each Hamming word with the samples, without feeding guesses back to WST.
void TeleinfDecoder::analog(const uint8_t* samples,int64_t frame) {
    if(!view.revision || frame-since>12)return;
    struct Templates {
        float code[16][30]{};
        Templates(){
            for(int n=0;n<16;n++){
                float norm=0;
                for(int k=1;k<=30;k++){
                    float& v=code[n][k-1];
                    for(int j=0;j<32;j++){
                        int d=k-j;
                        if(std::abs(d)<=9)v+=((ham::CODEWORDS[n]>>(j/4))&1?1:-1)*std::exp(-d*d/16.f);
                    }
                    norm+=v*v;
                }
                for(float& x:code[n])x/=std::sqrt(norm);
            }
        }
    };
    static const Templates t;
    float best=0.76f*42;
    int row=0;
    std::string data;
    for(int phase=400;phase<444;phase++){
        int h[42]{};
        float total=0;
        for(int a=0;a<42;a++){
            float x[30],norm=1;
            for(int k=0;k<30;k++){
                float pos=phase*.25f+(32*a+k+1)*(1728.f/(444*4));
                int i=int(pos);
                x[k]=samples[i]-110.f+(pos-i)*(samples[i+1]-samples[i]);
                norm+=x[k]*x[k];
            }
            float score=-1e9f;
            for(int n=0;n<16;n++){
                float s=0;
                for(int j=0;j<30;j++)s+=x[j]*t.code[n][j];
                if(s>score){score=s;h[a]=n;}
            }
            total+=score/std::sqrt(norm);
            if(a==0 && (h[0]&7)!=7)break;
            int r=h[1]*2+(h[0]>>3);
            // A weak second address word can produce a large jump. Allow
            // a sequential candidate only with matching odd/even parity.
            if(a==1 && active>=0 && r>last+8 && last>=2 && score/std::sqrt(norm)<.55f){
                int candidate=last+((r^last)&1);
                if(candidate<=23)h[1]=candidate/2;
                r=h[1]*2+(h[0]>>3);
            }
            if(a==1 && (r<2 || r>23 || (r!=2 && r!=4 && (active<0 || r<last || r>last+8))))break;
            if(a==7 && total<4.f)break;
            // Select the sampling phase using both waveform fit and the
            // numeric field alphabet. Never force a particular digit.
            if(a==41){
                if(total<.56f*42)break;
                for(int j=2;j<42;j+=2){
                    int c=h[j]+16*h[j+1];
                    if((c>='0' && c<='9') || c==' ' || c=='.' || c=='\r' || c=='\n')total+=.483f;
                }
            }
            if(a==41 && total>best){
                best=total;
                row=r;
                data.clear();
                for(int j=2;j<42;j+=2)data+=char(h[j]+16*h[j+1]);
            }
        }
    }
    if(!row)return;
    // A lost page header can leave the "Обыкновенные" block between
    // P2 and P4. Identify this as a candidate only, never as verified P3.
    if(row==4 && view.pages[1].present() && !view.pages[2].present() &&
       frame-view.pages[1].frame<8 && data.find("\r\n\xce\xe1\xfb\xea")!=std::string::npos){
        active=2;last=1;since=frame;
        view.pages[2].inferred=true;
    }
    if(row==2 && !marker(data))return;
    if(row!=2 && (active<0 || row<last || row>last+8))return;
    if(row!=2 && row==last){
        const auto& prev=view.pages[active].rows[row];
        if(!prev.missing && !prev.estimated && prev.fixed<6)return;
        int agree=0;
        for(size_t j=0;j<prev.data.size();j++)agree+=prev.data[j]==data[j];
        if(agree<6)return;
    }
    int readable=0;
    for(unsigned char c:data)readable+=c==' ' || (c>='0' && c<='9') || c>=192 || c=='.' || c=='\r' || c=='\n';
    if(row!=2 && (readable<10 || data.find_first_of("0123456789")==data.npos))return;
    // Partial last packets are padded with uncoded spaces. Stop before
    // treating those spaces as Hamming data.
    auto end=data.find("\r\n");
    if(end!=data.npos && end+2<data.size()){
        bool padding=true;
        for(size_t j=end+2;j<data.size();j++){
            // The repeated space waveform fits D/L and their high-bit variants.
            int c=data[j]&127;
            if(c!='D' && c!='L' && c!='F')padding=false;
        }
        if(padding)data.resize(end+2);
    }
    put(row,{data,0,0,true},frame);
}
