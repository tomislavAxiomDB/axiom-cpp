#pragma once

// Standalone serial exact-positive experiment. Immutable trained coordinates,
// sparse live occupancy, and per-word activation floors; no native MVCC path.
// Unsupported committed insertions remain UNKNOWN and retain no original key.
#include "research_arbitrary_key_base.h"
#include <array>
#include <cmath>
#include <memory>
#include <numeric>

namespace exactkeys {

class StableGeneratorMembership {
    struct Polynomial { uint32_t column = 0; std::array<double,4> coefficients{}; };
    struct Word { uint32_t index = 0; uint64_t bits = 0, activation_floor = 0; };
    struct Model {
        size_t length = 0, training_count = 0, primary = 0;
        uint32_t lower = 0, upper = 0;
        std::vector<uint8_t> prefix;
        // Constant chunks are literal; variable slots are zero and overridden.
        std::vector<uint32_t> constants;
        std::vector<Polynomial> variables;
        std::vector<Word> occupancy;
    };
    struct FitWorkspace {
        std::array<long double,7> moments{};
        std::array<long double,4> rhs{};
        std::array<std::array<long double,5>,4> matrix{};
    };
    size_t min_context_, max_key_, radius_, budget_;
    unsigned degree_;
    uint64_t source_, latest_;
    size_t certified_ = 0, admitted_ = 0, rejected_ = 0;
    std::vector<std::unique_ptr<Model>> models_;
    Memory peak_{}, workspace_{};

    static Memory Add(Memory a, Memory b) { a += b; return a; }
    static Memory ModelMemory(const Model* m) {
        Memory out{sizeof(Model),sizeof(Model)};
#if defined(__GLIBC__)
        out.usable = malloc_usable_size(const_cast<Model*>(m));
#endif
        out += VectorMemory(m->prefix); out += VectorMemory(m->constants);
        out += VectorMemory(m->variables); out += VectorMemory(m->occupancy);
        return out;
    }
    void Observe(const Model* candidate = nullptr, Memory extra = {}) {
        auto owned = Add(Add(memory(),workspace_),extra);
        if (candidate) owned += ModelMemory(candidate);
        peak_.requested = std::max(peak_.requested,owned.requested);
        peak_.usable = std::max(peak_.usable,owned.usable);
    }
    bool Fits(Memory m) const { return m.requested <= budget_ && m.usable <= budget_; }
    static long double X(uint32_t coordinate, size_t count) {
        return 2.0L*coordinate/(count-1)-1.0L;
    }
    static long double Evaluate(const Polynomial& p, const Model& m, uint32_t coordinate) {
        const auto x = X(coordinate,m.training_count);
        long double value = p.coefficients[3];
        for (unsigned j=3;j>0;--j) value = value*x+p.coefficients[j-1];
        return value;
    }
    static bool Predict(const Polynomial& p,const Model& m,uint32_t coordinate,uint32_t& out) {
        const auto value = Evaluate(p,m,coordinate);
        // No clamping: an extrapolation outside the component domain fails.
        if (!std::isfinite(value) || value < 0 || value > UINT32_MAX) return false;
        const auto rounded = std::floor(value+0.5L);
        if (rounded > UINT32_MAX) return false;
        out = static_cast<uint32_t>(rounded); return true;
    }
    static uint32_t Component(std::string_view key,size_t prefix,size_t column) {
        uint32_t value = 0;
        const size_t first = prefix+column*4;
        for (size_t j=0;j<4;++j) {
            value <<= 8;
            if (first+j<key.size()) value |= static_cast<unsigned char>(key[first+j]);
        }
        return value;
    }
    static bool PrefixMatches(const Model& m,std::string_view key) {
        return key.size()==m.length && (m.prefix.empty() ||
               std::memcmp(key.data(),m.prefix.data(),m.prefix.size())==0);
    }
    bool ExactSuffix(const Model& m,uint32_t coordinate,std::string_view key) const {
        size_t variable = 0;
        for (size_t column=0;column<m.constants.size();++column) {
            uint32_t value = m.constants[column];
            if (variable<m.variables.size() && m.variables[variable].column==column) {
                if (!Predict(m.variables[variable++],m,coordinate,value)) return false;
            }
            // Also verifies zero padding on a final short chunk. This may
            // conservatively reject a coordinate; it cannot invent key bytes.
            if (value != Component(key,m.prefix.size(),column)) return false;
        }
        return true;
    }
    bool Locate(const Model& m,std::string_view key,uint32_t& coordinate) const {
        if (!PrefixMatches(m,key)) return false;
        const auto& primary = m.variables[m.primary];
        const uint32_t target = Component(key,m.prefix.size(),primary.column);
        uint64_t low=m.lower,high=uint64_t(m.upper)+1;
        while (low<high) {
            const uint32_t middle = static_cast<uint32_t>(low+(high-low)/2);
            uint32_t predicted = 0;
            if (!Predict(primary,m,middle,predicted)) return false;
            if (predicted<target) low=uint64_t(middle)+1; else high=middle;
        }
        // Candidate selection is fixed by key bytes and immutable model bounds,
        // never by occupancy, allocation capacity, or mutation history.
        const uint64_t first=low>radius_ ? std::max<uint64_t>(m.lower,low-radius_) : m.lower;
        const uint64_t last=std::min<uint64_t>(m.upper,low+std::min<size_t>(radius_,UINT32_MAX));
        for (uint64_t c=first;c<=last;++c) {
            if (ExactSuffix(m,static_cast<uint32_t>(c),key)) {
                coordinate=static_cast<uint32_t>(c); return true;
            }
        }
        return false;
    }
    static auto FindWord(Model& m,uint32_t index) {
        return std::lower_bound(m.occupancy.begin(),m.occupancy.end(),index,
            [](const Word& word,uint32_t wanted){return word.index<wanted;});
    }
    static auto FindWord(const Model& m,uint32_t index) {
        return std::lower_bound(m.occupancy.begin(),m.occupancy.end(),index,
            [](const Word& word,uint32_t wanted){return word.index<wanted;});
    }
    bool AddBit(Model& m,uint32_t coordinate,uint64_t seq,bool candidate) {
        const uint32_t index=coordinate/64;
        auto found=FindWord(m,index);
        if (found==m.occupancy.end() || found->index!=index) {
            const size_t position=static_cast<size_t>(found-m.occupancy.begin());
            if (m.occupancy.size()==m.occupancy.capacity()) {
                const size_t required=m.occupancy.size()+1;
                size_t capacity=std::max(required,m.occupancy.capacity()*2);
                if (!candidate) {
                    const auto before=memory();const auto old=VectorMemory(m.occupancy);
                    const size_t available=budget_-before.requested+old.requested;
                    if (required>available/sizeof(Word)) return false;
                    capacity=std::min(capacity,available/sizeof(Word));
                }
                std::vector<Word> replacement;replacement.reserve(capacity);
                Observe(candidate?&m:nullptr,Add(VectorMemory(replacement),Memory{sizeof(replacement),sizeof(replacement)}));
                if (!candidate) {
                    auto after=memory();const auto old=VectorMemory(m.occupancy);
                    after.requested-=old.requested;after.usable-=old.usable;
                    after+=VectorMemory(replacement);
                    if (!Fits(after)) return false;
                }
                replacement.insert(replacement.end(),m.occupancy.begin(),m.occupancy.end());
                m.occupancy.swap(replacement);
            }
            found=m.occupancy.insert(m.occupancy.begin()+position,Word{index,0,seq});
        }
        const uint64_t bit=uint64_t{1}<<(coordinate%64);
        const bool newly_live=!(found->bits&bit);
        found->bits|=bit;found->activation_floor=std::max(found->activation_floor,seq);
        if (!candidate && newly_live) ++certified_;
        return true;
    }
    void Fit(const std::vector<std::string>& keys,const std::vector<size_t>& indices,
             size_t begin,size_t end,Model& model,Polynomial& polynomial,FitWorkspace& work) const {
        work.rhs.fill(0);
        const unsigned fitted=static_cast<unsigned>(std::min<size_t>(degree_,end-begin-1));
        for (size_t i=begin;i<end;++i) {
            const auto x=X(static_cast<uint32_t>(i-begin),end-begin);
            const auto value=Component(keys[indices[i]],model.prefix.size(),polynomial.column);
            long double power=1;
            for (unsigned j=0;j<=fitted;++j) {work.rhs[j]+=value*power;power*=x;}
        }
        for (unsigned row=0;row<=fitted;++row) {
            for (unsigned column=0;column<=fitted;++column) work.matrix[row][column]=work.moments[row+column];
            work.matrix[row][fitted+1]=work.rhs[row];
        }
        for (unsigned pivot=0;pivot<=fitted;++pivot) {
            unsigned best=pivot;
            for (unsigned row=pivot+1;row<=fitted;++row)
                if (std::fabs(work.matrix[row][pivot])>std::fabs(work.matrix[best][pivot])) best=row;
            if (best!=pivot) std::swap(work.matrix[best],work.matrix[pivot]);
            const auto divisor=work.matrix[pivot][pivot];
            if (!(std::fabs(divisor)>0)) throw std::runtime_error("singular stable generator fit");
            for (unsigned column=pivot;column<=fitted+1;++column) work.matrix[pivot][column]/=divisor;
            for (unsigned row=0;row<=fitted;++row) if (row!=pivot) {
                const auto factor=work.matrix[row][pivot];
                for (unsigned column=pivot;column<=fitted+1;++column) work.matrix[row][column]-=factor*work.matrix[pivot][column];
            }
        }
        for (unsigned j=0;j<=fitted;++j) {
            polynomial.coefficients[j]=static_cast<double>(work.matrix[j][fitted+1]);
            if (!std::isfinite(polynomial.coefficients[j])) throw std::runtime_error("nonfinite stable fit");
        }
    }
    static bool SafeInterval(const Model& m,const Polynomial& p,uint32_t lower,uint32_t upper) {
        const auto first=Evaluate(p,m,lower),last=Evaluate(p,m,upper);
        if (!std::isfinite(first)||!std::isfinite(last)||first<0||last>UINT32_MAX||last<first) return false;
        if (lower==upper) return true;
        // P(t+1)-P(t) is quadratic in normalized x. Checking its endpoints
        // and interior minimum proves a fixed increasing integer-coordinate
        // branch, including quadratic P with P'(0)=0. A conservative half-unit
        // bound permits rounded ties; Locate deterministically probes ties.
        const long double h=2.0L/(m.training_count-1);
        const long double a=3*h*p.coefficients[3];
        const long double b=2*h*p.coefficients[2]+3*h*h*p.coefficients[3];
        const long double c=h*p.coefficients[1]+h*h*p.coefficients[2]+h*h*h*p.coefficients[3];
        const auto x0=X(lower,m.training_count),x1=X(upper-1,m.training_count);
        auto difference=[&](long double x){return (a*x+b)*x+c;};
        long double minimum=std::min(difference(x0),difference(x1));
        if (a>0) {const auto vertex=-b/(2*a);if(vertex>x0&&vertex<x1) minimum=std::min(minimum,difference(vertex));}
        return std::isfinite(minimum)&&minimum>=0.5L;
    }
    bool SelectPrimary(Model& model,const std::vector<std::string>& keys,
                       const std::vector<size_t>& indices,size_t begin,size_t end) const {
        long double best=-1;
        for (size_t variable=0;variable<model.variables.size();++variable) {
            const auto& p=model.variables[variable];
            uint32_t previous=Component(keys[indices[begin]],model.prefix.size(),p.column);
            const uint32_t first=previous;
            bool increasing=true;
            for(size_t i=begin+1;i<end;++i) {
                const auto value=Component(keys[indices[i]],model.prefix.size(),p.column);
                if(value<=previous){increasing=false;break;}previous=value;
            }
            if(!increasing)continue;
            uint32_t lower=0,prediction=0;
            while(lower<end-begin&&!Predict(p,model,lower,prediction))++lower;
            if(lower>=end-begin||!SafeInterval(model,p,lower,static_cast<uint32_t>(end-begin-1)))continue;
            uint64_t low=end-begin-1,high=UINT32_MAX;
            while(low<high) {
                const uint32_t middle=static_cast<uint32_t>(low+(high-low+1)/2);
                if(SafeInterval(model,p,lower,middle))low=middle;else high=uint64_t(middle)-1;
            }
            const long double score=static_cast<long double>(previous)-first;
            if(score>best){best=score;model.primary=variable;model.lower=lower;model.upper=static_cast<uint32_t>(low);}
        }
        return best>=0;
    }
    bool TryModel(const std::vector<std::string>& keys,const std::vector<size_t>& indices,
                  size_t begin,size_t end,size_t prefix,FitWorkspace& work) {
        auto candidate=std::make_unique<Model>();auto& m=*candidate;
        m.length=keys[indices[begin]].size();m.training_count=end-begin;
        m.prefix.assign(keys[indices[begin]].begin(),keys[indices[begin]].begin()+prefix);Observe(&m);
        const size_t columns=(m.length-prefix+3)/4;
        m.constants.resize(columns);Observe(&m);
        size_t varying=0;
        for(size_t column=0;column<columns;++column) {
            const auto value=Component(keys[indices[begin]],prefix,column);bool constant=true;
            for(size_t i=begin+1;i<end&&constant;++i)constant=Component(keys[indices[i]],prefix,column)==value;
            m.constants[column]=constant?value:0;varying+=!constant;
        }
        if(!varying)return false;
        m.variables.reserve(varying);Observe(&m);
        work.moments.fill(0);
        for(size_t i=0;i<end-begin;++i){const auto x=X(static_cast<uint32_t>(i),end-begin);long double power=1;
            for(auto& moment:work.moments){moment+=power;power*=x;}}
        for(size_t column=0;column<columns;++column) {
            const auto value=Component(keys[indices[begin]],prefix,column);bool constant=true;
            for(size_t i=begin+1;i<end&&constant;++i)constant=Component(keys[indices[i]],prefix,column)==value;
            if(!constant){Polynomial p;p.column=static_cast<uint32_t>(column);Fit(keys,indices,begin,end,m,p,work);m.variables.push_back(p);}
        }
        if(!SelectPrimary(m,keys,indices,begin,end))return false;
        size_t covered=0;
        for(size_t i=begin;i<end;++i){uint32_t coordinate=0;
            if(Locate(m,keys[indices[i]],coordinate)){
                auto word=FindWord(m,coordinate/64);
                const bool already=word!=m.occupancy.end()&&word->index==coordinate/64&&(word->bits&(uint64_t{1}<<(coordinate%64)));
                if(already)throw std::logic_error("distinct source keys share a stable coordinate");
                AddBit(m,coordinate,source_,true);++covered;
            }}
        Observe(&m);
        if(covered<min_context_||ModelMemory(&m).requested>=covered*m.length)return false;
        auto final=Add(memory(),ModelMemory(&m));
        std::vector<std::unique_ptr<Model>> replacement;
        if(models_.size()==models_.capacity()) {
            replacement.reserve(models_.size()+1);
            Observe(&m,Add(VectorMemory(replacement),Memory{sizeof(replacement),sizeof(replacement)}));
            const auto old=VectorMemory(models_);final.requested-=old.requested;final.usable-=old.usable;
            final+=VectorMemory(replacement);
        }
        if(!Fits(final))return false;
        if(replacement.capacity()) {for(auto& model:models_)replacement.push_back(std::move(model));models_.swap(replacement);}
        models_.push_back(std::move(candidate));certified_+=covered;Observe();return true;
    }
    void Discover(const std::vector<std::string>& keys,const std::vector<size_t>& indices,
                  size_t begin,size_t end,FitWorkspace& work) {
        if(end-begin<std::max<size_t>(min_context_,2))return;
        const auto& first=keys[indices[begin]];const auto& last=keys[indices[end-1]];
        size_t prefix=0;while(prefix<first.size()&&first[prefix]==last[prefix])++prefix;
        if(TryModel(keys,indices,begin,end,prefix,work)||prefix==first.size())return;
        for(size_t next=begin;next<end;) {
            size_t finish=next+1;
            while(finish<end&&keys[indices[finish]][prefix]==keys[indices[next]][prefix])++finish;
            Discover(keys,indices,next,finish,work);next=finish;
        }
    }
public:
    StableGeneratorMembership(const std::vector<std::string>& sortedkeys,size_t min_context_entries,
        size_t max_key_bytes,unsigned degree,size_t candidate_radius,size_t owned_budget_bytes,uint64_t source_seq=0)
        :min_context_(min_context_entries),max_key_(max_key_bytes),radius_(candidate_radius),budget_(owned_budget_bytes),
         degree_(degree),source_(source_seq),latest_(source_seq) {
        if(!min_context_||!max_key_||max_key_>4096||budget_<sizeof(*this)||radius_>UINT32_MAX||
           (degree_!=0&&degree_!=1&&degree_!=3)||sortedkeys.size()>UINT32_MAX)
            throw std::invalid_argument("invalid stable generator configuration");
        for(size_t i=0;i<sortedkeys.size();++i)
            if(sortedkeys[i].size()>max_key_||(i&&sortedkeys[i-1]>=sortedkeys[i]))
                throw std::invalid_argument("stable source must be bounded sorted unique bytes");
        std::vector<size_t> indices(sortedkeys.size());std::iota(indices.begin(),indices.end(),0);
        std::sort(indices.begin(),indices.end(),[&](size_t a,size_t b){return sortedkeys[a].size()!=sortedkeys[b].size()?
                  sortedkeys[a].size()<sortedkeys[b].size():a<b;});
        FitWorkspace work;
        workspace_=Add(VectorMemory(indices),Memory{sizeof(indices)+sizeof(work),sizeof(indices)+sizeof(work)});Observe();
        for(size_t begin=0;begin<indices.size();) {
            size_t end=begin+1;while(end<indices.size()&&sortedkeys[indices[end]].size()==sortedkeys[indices[begin]].size())++end;
            Discover(sortedkeys,indices,begin,end,work);begin=end;
        }
        size_t verified=0;for(const auto& key:sortedkeys)verified+=contains(key,source_);
        if(verified!=certified_)throw std::logic_error("stable initial canonical coverage mismatch");
        Observe();workspace_={};
        if(!Fits(memory()))throw std::logic_error("stable resident budget exceeded");
    }
    StableGeneratorMembership(const StableGeneratorMembership&)=delete;
    StableGeneratorMembership& operator=(const StableGeneratorMembership&)=delete;
    bool contains(std::string_view key,uint64_t snapshot) const {
        if(key.size()>max_key_||snapshot<source_)return false;
        for(const auto& owned:models_){const auto& m=*owned;uint32_t coordinate=0;
            if(!Locate(m,key,coordinate))continue;
            const auto word=FindWord(m,coordinate/64);
            if(word!=m.occupancy.end()&&word->index==coordinate/64&&snapshot>=word->activation_floor&&
               (word->bits&(uint64_t{1}<<(coordinate%64))))return true;
        }return false;
    }
    bool current(std::string_view key) const{return contains(key,latest_);}
    void set(std::string_view key,bool present,uint64_t seq) {
        if(key.size()>max_key_||seq<latest_)throw std::invalid_argument("invalid stable mutation");
        if(present) {
            bool admitted=false;
            for(auto& owned:models_){uint32_t coordinate=0;
                if(Locate(*owned,key,coordinate)){admitted=AddBit(*owned,coordinate,seq,false);break;}}
            if(admitted)++admitted_;else ++rejected_;
        } else {
            for(auto& owned:models_){uint32_t coordinate=0;if(!Locate(*owned,key,coordinate))continue;
                auto word=FindWord(*owned,coordinate/64);
                if(word!=owned->occupancy.end()&&word->index==coordinate/64){const uint64_t bit=uint64_t{1}<<(coordinate%64);
                    if(word->bits&bit){word->bits&=~bit;--certified_;}}}
        }
        latest_=seq;
    }
    Memory memory() const {
        auto out=Add(Memory{sizeof(*this),sizeof(*this)},VectorMemory(models_));
        for(const auto& m:models_)out+=ModelMemory(m.get());
        return out;
    }
    Memory construction_peak() const{return peak_;}
    uint64_t source_seq() const{return source_;}
    size_t certified_entries() const{return certified_;}
    size_t model_count() const{return models_.size();}
    size_t admitted_insertions() const{return admitted_;}
    size_t rejected_insertions() const{return rejected_;}
    size_t occupancy_bytes() const{size_t n=0;for(const auto& m:models_)n+=VectorMemory(m->occupancy).requested;return n;}
    size_t parameter_bytes() const{size_t n=0;for(const auto& m:models_)n+=m->variables.size()*sizeof(std::array<double,4>);return n;}
    size_t literal_bytes() const{size_t n=0;for(const auto& m:models_)n+=m->prefix.size()+m->constants.size()*sizeof(uint32_t);return n;}
};

} // namespace exactkeys
