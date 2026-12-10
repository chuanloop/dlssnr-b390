#pragma once
#include <cstdint>
#include <type_traits>
#include <map>
#include <set>
#include <sstream>
#include <tuple>
#include <vector>
#include <string>
#include <fstream>
#include <filesystem>

struct Resource { std::string name,file; size_t bytes=0; int pool=-1; };
struct Descriptor { unsigned resource; size_t offset,bytes; };
struct MatrixView { int dest,slot; size_t offset; int k,n; std::string layout; };
struct Route {
    std::string name; std::array<int32_t,32> pc{};
    std::array<unsigned,3> grid{};
    std::map<int,Descriptor> desc; std::vector<MatrixView> matrices;
};
struct Graph {
    std::vector<Resource> resources; std::vector<Route> passes;
    std::map<int,size_t> pools;
    Graph()=default;
    explicit Graph(const fs::path& dir) {
        std::ifstream input(dir/"route-plan.tsv"); std::string line; Route* current=nullptr;
        while(std::getline(input,line)) {
            std::istringstream t(line);std::string op;std::getline(t,op,'\t');
            if(op=="BUFFER"){
                unsigned i; t>>i; t.ignore(); Resource r; std::getline(t,r.name,'\t');t>>r.bytes;t.ignore();std::getline(t,r.file);
                if(i!=resources.size()) throw std::runtime_error("Wrong resource order");
                resources.push_back(r);
            } else if(op=="PASS"){
                unsigned i,row; t>>i>>row;t.ignore();if(i!=passes.size()) throw std::runtime_error("Wrong ordinal");
                current=&passes.emplace_back();std::getline(t,current->name,'\t'); std::string spv;std::getline(t,spv,'\t');char delim;
                t>>current->grid[0]>>delim>>current->grid[1]>>delim>>current->grid[2];
            } else if(op=="PUSH"){size_t count=0;int32_t n;while(t>>n) current->pc.at(count++)=n; if(!t.eof()||(count!=16 && count!=32))throw std::runtime_error("Invalid push words");t.clear();}
            else if(op=="BIND"){int slot;Descriptor b;t>>slot>>b.resource>>b.offset>>b.bytes;current->desc.emplace(slot,b);}
            if(!t)throw std::runtime_error("Truncated route");
        }
        if(passes.size()!=193)throw std::runtime_error("Unexpected pass count");
        std::ifstream slots(dir/"pool.tsv"); int rid,pool;size_t capacity;
        while(slots>>rid>>pool>>capacity){resources.at(rid).pool=pool;pools[pool]=capacity;}
        if(pools.empty())throw std::runtime_error("Missing activation pool");
        std::ifstream weights(dir/"matrices.tsv"); unsigned ord;MatrixView v;
        while(weights>>ord>>v.dest>>v.slot>>v.offset>>v.k>>v.n>>v.layout) passes.at(ord).matrices.push_back(v);
        if(!weights.eof()||passes[41].matrices.size()!=3)throw std::runtime_error("Missing matrix bindings");
    }
};
// Decode the source matrix's physical ordering in two independent traversals:
// a canonical K,N walk packs VNNI; a scan of the original storage checks that
// every raw half word returns to its original position (including signed zero).
template<class Storage=Word>
inline std::vector<Storage> pack_view(const Words& raw,const MatrixView& v,size_t binding_words,Words* recovered=nullptr) {
    const size_t base=binding_words+v.offset,size=size_t(v.k)*v.n;
    if(v.k<=0||v.n<=0||v.k%16||v.n%16||base>raw.size()||size>raw.size()-base) throw std::runtime_error("Matrix extent outside material");
    const bool column=v.layout=="column",row=v.layout=="row",innerrow=v.layout=="tile16row";
    const int tile=v.layout=="tile32"?32:16;
    if(!column&&!row&&!innerrow&&v.layout!="tile32"&&v.layout!="tile16") throw std::runtime_error("Unknown frozen layout "+v.layout);
    static_assert(std::is_same_v<Storage,Word> || std::is_same_v<Storage,uint8_t>);
    std::vector<Storage> packed(size);
    for(int k=0;k<v.k;++k) for(int n=0;n<v.n;++n) {
        const size_t src=column?n*v.k+k:row?k*v.n+n:(n/tile)*tile*v.k+(k/16)*tile*16+(innerrow?(k%16)*tile+n%tile:(n%tile)*16+k%16);
        const Word word=raw[base+src];
        if constexpr(std::is_same_v<Storage,uint8_t>){
            if(word & 0x407fu) throw std::runtime_error("Body weight exceeds lossless byte alphabet");
            packed[packed_index(v.n,k,n)]=uint8_t(((word>>8)&0x80u)|((word>>7)&0x7fu));
        }else packed[packed_index(v.n,k,n)]=word;
    }
    for(size_t i=0;i<size;++i){
        const unsigned inner=i%(tile*16),within=i%(tile*v.k);
        const int k=column?i%v.k:row?i/v.n:(within/(tile*16))*16+(innerrow?inner/tile:inner%16);
        const int n=column?i/v.k:row?i%v.n:(i/(tile*v.k))*tile+(innerrow?inner%tile:inner/16);
        Word decoded=packed[packed_index(v.n,k,n)];
        if constexpr(std::is_same_v<Storage,uint8_t>){
            const Word u=Word(decoded<<7);
            decoded=Word(u+(u&0x4000u));
        }
        if(recovered)(*recovered)[base+i]=decoded;
        if(raw[base+i]!=decoded)throw std::runtime_error("Weight permutation mismatch");
    }
    return packed;
}
