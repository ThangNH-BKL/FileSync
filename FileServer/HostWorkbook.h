#pragma once
#include "HostReport.h"
#include <cstdio>
#include <utility>
namespace fsyn::host_report {
namespace detail {
// A fixed set of six UTF-8 parts. Stored ZIP entries avoid an Office, DLL or COM dependency.
class Package {
    std::string bytes_,directory_;
    uint16_t count_=0;
    static uint32_t Size(size_t n){
        if(n>0xffffffffu)throw std::length_error("Report exceeds ZIP32");
        return static_cast<uint32_t>(n);
    }
    static void Word(std::string& s,uint32_t v){s+=char(v);s+=char(v>>8);}
    static void Dword(std::string& s,uint32_t v){Word(s,v);Word(s,v>>16);}
    static uint32_t Crc(std::string_view v){
        static const auto table=[]{
            std::array<uint32_t,256> t{};
            for(unsigned i=0;i<256;++i){
                uint32_t c=i;
                for(int b=0;b<8;++b)c=(c>>1)^((c&1)?0xedb88320u:0u);
                t[i]=c;
            }
            return t;
        }();
        uint32_t c=~0u;
        for(unsigned char x:v)c=(c>>8)^table[(c^x)&255];
        return ~c;
    }
public:
    void Add(std::string_view name,std::string_view part){
        const auto offset=Size(bytes_.size()),size=Size(part.size());
        std::string fields;
        Word(fields,20);Word(fields,0x800);Word(fields,0);Word(fields,0);Word(fields,33);
        Dword(fields,Crc(part));Dword(fields,size);Dword(fields,size);
        Word(fields,Size(name.size()));Word(fields,0);
        Dword(bytes_,0x04034b50);bytes_+=fields;bytes_+=name;bytes_+=part;
        Dword(directory_,0x02014b50);Word(directory_,20);directory_+=fields;
        directory_.append(10,'\0');Dword(directory_,offset);directory_+=name;
        ++count_;
    }
    std::string Finish(){
        auto start=Size(bytes_.size());
        bytes_+=directory_;
        Dword(bytes_,0x06054b50);Dword(bytes_,0);Word(bytes_,count_);Word(bytes_,count_);
        Dword(bytes_,Size(directory_.size()));Dword(bytes_,start);Word(bytes_,0);
        Size(bytes_.size());
        return std::move(bytes_);
    }
};
inline void Text(std::string& out,std::string_view value){
    size_t units=0;
    for(size_t i=0;i<value.size();++i){
        const auto c=static_cast<unsigned char>(value[i]);
        if((c&0xc0)!=0x80) units+=c>=0xf0?2:1;
        if(units>32767)throw std::length_error("Excel cell too long");
        if(c=='&')out+="&amp;";
        else if(c=='<')out+="&lt;";
        else if(c=='>')out+="&gt;";
        else if(c=='_'&&i+6<value.size()&&value[i+1]=='x'&&value[i+6]=='_'
            &&value.substr(i+2,4).find_first_not_of("0123456789abcdefABCDEF")==std::string_view::npos)
            out+="_x005F_";
        else if(c<32&&c!='\t'&&c!='\n')out+=' ';
        else if(c==0xef&&(value.substr(i,3)=="\xef\xbf\xbe"||value.substr(i,3)=="\xef\xbf\xbf")){
            out+=' ';i+=2;
        }else out+=char(c);
    }
}
inline std::string Styles(){
    std::string x=R"(<styleSheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main"><fonts count="8">)";
    int i=0;
    for(auto color:{"192F47","214566","174F87","805400","08603E","20252B","A51622","9C4302"}){
        x+="<font>";if(i++)x+="<b/>";
        x+="<sz val=\"10\"/><color rgb=\"FF"+std::string(color)+"\"/><name val=\"Segoe UI\"/></font>";
    }
    x+=R"(</fonts><fills count="10"><fill><patternFill patternType="none"/></fill><fill><patternFill patternType="gray125"/></fill>)";
    for(auto color:{"E5EEF8","FFFFFF","F0F7FF","FFF4C9","DAF5E7","EBEFF4","FFE0E0","FFE7CB"})
        x+="<fill><patternFill patternType=\"solid\"><fgColor rgb=\"FF"+std::string(color)+"\"/><bgColor indexed=\"64\"/></patternFill></fill>";
    x+=R"(</fills><borders count="2"><border/><border><right style="thin"><color rgb="FFDAE5F0"/></right><bottom style="thin"><color rgb="FFDAE5F0"/></bottom></border></borders><cellStyleXfs count="1"><xf numFmtId="0" fontId="0" fillId="0" borderId="0"/></cellStyleXfs><cellXfs count="13"><xf numFmtId="0" fontId="0" fillId="0" borderId="0" xfId="0"/>)";
    const auto style=[&](int font,int fill,bool left=false){
        x+="<xf numFmtId=\"0\" fontId=\""+std::to_string(font)+"\" fillId=\""+std::to_string(fill)+
           "\" borderId=\"1\" xfId=\"0\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\""+
           (left?"left":"center")+"\" vertical=\"center\" "+(font==1?"wrapText=\"1\"":left?"indent=\"1\"":"")+"/></xf>";
    };
    style(1,2);
    for(int fill:{3,4}){style(2,fill);style(0,fill,true);style(0,fill);}
    for(int j=0;j<5;++j)style(3+j,5+j);
    return x+R"(</cellXfs><cellStyles count="1"><cellStyle name="Normal" xfId="0" builtinId="0"/></cellStyles></styleSheet>)";
}
inline int Status(HostRowState s){
    switch(s){
    case HostRowState::Syncing:return 8;
    case HostRowState::Done:return 9;
    case HostRowState::Error:return 11;
    case HostRowState::Paused:return 12;
    default:return 10;
    }
}
inline std::string Sheet(const std::vector<Row>& rows){
    if(rows.size()>1048575)throw std::length_error("Too many rows");
    std::string x=R"(<worksheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main"><sheetViews><sheetView showGridLines="0" workbookViewId="0"><pane xSplit="2" ySplit="1" topLeftCell="C2" activePane="bottomRight" state="frozen"/></sheetView></sheetViews><cols>)";
    std::array<size_t,16> widths{19,38,29,33,21,29,16,23,22,22,25,21,31,26,22,23};
    for(auto& row:rows)for(int j:{1,2,3,4,12})
        widths[j]=(std::max)(widths[j],(std::min)(size_t(j==1?95:55),row.cells[j].size()+size_t(6)));
    for(size_t j=0;j<widths.size();++j){
        const auto n=std::to_string(j+1);
        x+="<col min=\""+n+"\" max=\""+n+"\" width=\""+std::to_string(widths[j])+"\" customWidth=\"1\"/>";
    }
    x+="</cols><sheetData>";
    auto cell=[&](size_t j,const std::string& n,int style,std::string_view value){
        x+="<c r=\"";x+=char('A'+j);x+=n+"\" s=\""+std::to_string(style)+"\"";
        if(j==11&&!value.empty()&&value.find_first_not_of("0123456789")==std::string_view::npos){
            x+="><v>";x+=value;x+="</v></c>";return;
        }
        x+=" t=\"inlineStr\"><is><t xml:space=\"preserve\">";
        if(j==3&&style!=1)x+=u8"● ";
        Text(x,value);
        x+="</t></is></c>";
    };
    x+="<row r=\"1\" ht=\"39\" customHeight=\"1\">";
    for(size_t j=0;j<Headers.size();++j)cell(j,"1",1,Headers[j]);
    x+="</row>";
    std::string merges;
    size_t count=0;
    for(size_t i=0,g=0;i<rows.size();++g){
        const size_t first=i;
        size_t end=i+1;
        while(end<rows.size()&&rows[end].cells[0]==rows[i].cells[0])++end;
        if(end>i+1){
            merges+="<mergeCell ref=\"A"+std::to_string(i+2)+":A"+std::to_string(end+1)+"\"/>";
            ++count;
        }
        int base=g%2?5:2;
        for(;i<end;++i){
            const auto n=std::to_string(i+2);
            x+="<row r=\""+n+"\" ht=\"28\" customHeight=\"1\">";
            for(size_t j=0;j<Headers.size();++j){
                auto style=j==0?base:j<3?base+1:j==3?Status(rows[i].state):base+2;
                cell(j,n,style,!j&&i!=first?std::string_view{}:std::string_view(rows[i].cells[j]));
            }
            x+="</row>";
        }
    }
    x+="</sheetData>";
    if(count)x+="<mergeCells count=\""+std::to_string(count)+"\">"+merges+"</mergeCells>";
    return x+"</worksheet>";
}
}
inline std::string Xlsx(const std::vector<Row>& rows){
    detail::Package p;
    p.Add("[Content_Types].xml",R"(<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/><Override PartName="/xl/workbook.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml"/><Override PartName="/xl/styles.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml"/><Override PartName="/xl/worksheets/sheet1.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml"/></Types>)");
    p.Add("_rels/.rels",R"(<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="xl/workbook.xml"/></Relationships>)");
    p.Add("xl/workbook.xml",R"(<workbook xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"><sheets><sheet name="CLIENT HOST" sheetId="1" r:id="rId1"/></sheets></workbook>)");
    p.Add("xl/_rels/workbook.xml.rels",R"(<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet" Target="worksheets/sheet1.xml"/><Relationship Id="rId2" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles" Target="styles.xml"/></Relationships>)");
    p.Add("xl/styles.xml",detail::Styles());
    p.Add("xl/worksheets/sheet1.xml",detail::Sheet(rows));
    return p.Finish();
}
} // namespace fsyn::host_report
