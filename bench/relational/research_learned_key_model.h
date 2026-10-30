#pragma once

// Trained rank-to-key model for standalone research, not a native database path.
// Every parameter is fitted from the actual supplied keys. Length and all bytes
// are identity; no external domain, generator or key-to-ID oracle is consulted.
#include "research_arbitrary_key_base.h"
#include <array>
#include <cmath>

namespace exactkeys {

class LearnedKeyModel {
    struct Block {
        std::size_t begin=0, count=0, prefix=0, prefix_length=0;
        std::size_t max_suffix=0, component=0;
    };
    struct Component {
        std::size_t parameters=0, payload=0;
        std::uint8_t width=0;
        bool raw=false;
    };
    struct FitWorkspace {
        std::array<long double,7> moments{};
        std::array<long double,4> rhs{};
        std::array<std::array<long double,5>,4> matrix{};
        std::array<double,4> coefficients{};
    };
    std::size_t count_=0, block_entries_=0, max_key_=0, valid_count_=0;
    unsigned degree_=0;
    bool model_only_=false;
    std::vector<Block> blocks_;
    std::vector<Component> components_;
    std::vector<double> parameters_;
    std::vector<std::uint8_t> prefixes_, payload_;
    std::vector<std::uint64_t> valid_;
    std::size_t residual_bytes_=0, raw_bytes_=0;
    Memory build_peak_{}, workspace_{};

    static Memory Add(Memory a,Memory b) { a+=b; return a; }
    void Observe(Memory extra={}) {
        const auto m=Add(Add(memory(),workspace_),extra);
        build_peak_.requested=std::max(build_peak_.requested,m.requested);
        build_peak_.usable=std::max(build_peak_.usable,m.usable);
    }
    // Growth explicitly retains both buffers until peak accounting has seen
    // their actual allocator capacities. Doubling is vector growth, not a
    // hidden benchmark resource limit; all unused capacity is charged.
    template<class T> void Resize(std::vector<T>& values,std::size_t size) {
        if (size>values.capacity()) {
            const auto maximum=values.max_size();
            if (size>maximum) throw std::length_error("learned vector size overflow");
            const auto doubled=values.capacity()>maximum/2 ? maximum : values.capacity()*2;
            std::vector<T> replacement;
            replacement.reserve(std::max(size,doubled));
            replacement.insert(replacement.end(),values.begin(),values.end());
            Observe(Add(VectorMemory(replacement),Memory{sizeof(replacement),sizeof(replacement)}));
            values=std::move(replacement);
        }
        values.resize(size); Observe();
    }
    static std::size_t Sum(std::size_t a,std::size_t b) {
        if (b>std::numeric_limits<std::size_t>::max()-a)
            throw std::length_error("learned byte count overflow");
        return a+b;
    }
    static std::size_t Bytes(std::size_t count,unsigned width) {
        if (width && count>(std::numeric_limits<std::size_t>::max()-7)/width)
            throw std::length_error("learned packed size overflow");
        return (count*width+7)/8;
    }
    static std::uint64_t Zigzag(std::int64_t value) {
        return value>=0 ? std::uint64_t(value)*2 : std::uint64_t(-value)*2-1;
    }
    static std::int64_t Unzigzag(std::uint64_t value) {
        return value&1 ? -static_cast<std::int64_t>(value>>1)-1 : static_cast<std::int64_t>(value>>1);
    }
    static unsigned Width(std::uint64_t value) {
        return value ? 64U-static_cast<unsigned>(__builtin_clzll(value)) : 0;
    }
    static long double X(std::size_t local,std::size_t count) {
        return count<=1 ? 0 : (2.0L*local)/(count-1)-1.0L;
    }
    static std::uint32_t Value(std::string_view key,const Block& b,std::size_t column) {
        const std::size_t suffix=key.size()-b.prefix_length;
        if (!column) return static_cast<std::uint32_t>(suffix);
        const std::size_t first=(column-1)*4;
        std::uint32_t value=0;
        for (std::size_t j=0;j<4;++j) {
            value<<=8;
            if (first+j<suffix) value|=static_cast<unsigned char>(key[b.prefix_length+first+j]);
        }
        return value;
    }
    static std::uint32_t Predict(const double* coefficients,unsigned degree,long double x) {
        long double value=coefficients[degree];
        for (unsigned j=degree;j>0;--j) value=value*x+coefficients[j-1];
        if (!(value>0)) return 0;
        if (value>=std::numeric_limits<std::uint32_t>::max())
            return std::numeric_limits<std::uint32_t>::max();
        return static_cast<std::uint32_t>(std::floor(value+0.5L));
    }
    void Fit(const std::vector<std::string>& keys,const Block& b,std::size_t column,
             FitWorkspace& w) const {
        w.rhs.fill(0); w.coefficients.fill(0);
        const unsigned fitted=static_cast<unsigned>(std::min<std::size_t>(degree_,b.count-1));
        for (std::size_t i=0;i<b.count;++i) {
            const long double x=X(i,b.count), value=Value(keys[b.begin+i],b,column);
            long double power=1;
            for (unsigned j=0;j<=fitted;++j) { w.rhs[j]+=value*power; power*=x; }
        }
        for (unsigned row=0;row<=fitted;++row) {
            for (unsigned col=0;col<=fitted;++col) w.matrix[row][col]=w.moments[row+col];
            w.matrix[row][fitted+1]=w.rhs[row];
        }
        for (unsigned pivot=0;pivot<=fitted;++pivot) {
            unsigned best=pivot;
            for (unsigned row=pivot+1;row<=fitted;++row)
                if (std::fabs(w.matrix[row][pivot])>std::fabs(w.matrix[best][pivot])) best=row;
            if (best!=pivot) std::swap(w.matrix[best],w.matrix[pivot]);
            const auto divisor=w.matrix[pivot][pivot];
            if (!(std::fabs(divisor)>0)) throw std::runtime_error("singular trained model");
            for (unsigned col=pivot;col<=fitted+1;++col) w.matrix[pivot][col]/=divisor;
            for (unsigned row=0;row<=fitted;++row) if (row!=pivot) {
                const auto factor=w.matrix[row][pivot];
                for (unsigned col=pivot;col<=fitted+1;++col)
                    w.matrix[row][col]-=factor*w.matrix[pivot][col];
            }
        }
        for (unsigned j=0;j<=fitted;++j) {
            w.coefficients[j]=static_cast<double>(w.matrix[j][fitted+1]);
            if (!std::isfinite(w.coefficients[j])) throw std::runtime_error("nonfinite trained model");
        }
    }
    void Put(std::size_t offset,std::size_t item,unsigned width,std::uint64_t value) {
        std::size_t bit=item*width;
        unsigned consumed=0;
        while (consumed<width) {
            const unsigned shift=static_cast<unsigned>(bit%8);
            const unsigned take=std::min(8U-shift,width-consumed);
            const auto mask=(std::uint64_t{1}<<take)-1;
            payload_[offset+bit/8]|=static_cast<std::uint8_t>(((value>>consumed)&mask)<<shift);
            consumed+=take; bit+=take;
        }
    }
    std::uint64_t Get(const Component& c,std::size_t item) const {
        std::size_t bit=item*c.width;
        unsigned consumed=0;
        std::uint64_t value=0;
        while (consumed<c.width) {
            const unsigned shift=static_cast<unsigned>(bit%8);
            const unsigned take=std::min(8U-shift,unsigned(c.width)-consumed);
            const auto mask=(std::uint64_t{1}<<take)-1;
            value|=((payload_[c.payload+bit/8]>>shift)&mask)<<consumed;
            consumed+=take;bit+=take;
        }
        return value;
    }
    std::uint32_t DecodeComponent(const Component& c,const Block& b,std::size_t local) const {
        if (c.raw) return static_cast<std::uint32_t>(Get(c,local));
        const auto prediction=Predict(parameters_.data()+c.parameters,degree_,X(local,b.count));
        if (model_only_) return prediction;
        const auto exact=static_cast<std::int64_t>(prediction)+Unzigzag(Get(c,local));
        if (exact<0 || exact>std::numeric_limits<std::uint32_t>::max())
            throw std::logic_error("corrupt learned residual reconstruction");
        return static_cast<std::uint32_t>(exact);
    }
    bool Decode(std::size_t rank,std::string& output) const {
        if (rank>=count_) return false;
        const auto& b=blocks_[rank/block_entries_];
        const auto local=rank-b.begin;
        const auto suffix=static_cast<std::size_t>(DecodeComponent(components_[b.component],b,local));
        if (suffix>b.max_suffix || suffix>max_key_-b.prefix_length) return false;
        output.resize(b.prefix_length+suffix);
        if (b.prefix_length) std::memcpy(output.data(),prefixes_.data()+b.prefix,b.prefix_length);
        for (std::size_t first=0;first<suffix;first+=4) {
            const auto word=DecodeComponent(components_[b.component+1+first/4],b,local);
            for (std::size_t j=0;j<4 && first+j<suffix;++j)
                output[b.prefix_length+first+j]=static_cast<char>(word>>(24-8*j));
        }
        return true;
    }
    static Memory StringHeap(const std::string& s) {
        const auto p=reinterpret_cast<std::uintptr_t>(s.data());
        const auto start=reinterpret_cast<std::uintptr_t>(&s);
        if (p>=start && p<start+sizeof(s)) return {};
        Memory m{s.capacity()+1,s.capacity()+1};
#if defined(__GLIBC__)
        m.usable=malloc_usable_size(const_cast<char*>(s.data()));
#endif
        return m;
    }

public:
    LearnedKeyModel(const std::vector<std::string>& keys,std::size_t block_entries,
                    std::size_t max_key_bytes,unsigned degree,bool model_only)
        : count_(keys.size()),block_entries_(block_entries),max_key_(max_key_bytes),
          degree_(degree),model_only_(model_only) {
        if (!block_entries || !max_key_bytes || max_key_bytes>4096 ||
            (degree!=0 && degree!=1 && degree!=3))
            throw std::invalid_argument("invalid learned model configuration");
        for (std::size_t i=0;i<keys.size();++i) {
            if (keys[i].size()>max_key_bytes || (i && keys[i-1]>=keys[i]))
                throw std::invalid_argument("learned input must be bounded sorted unique bytes");
        }
        FitWorkspace fit;
        workspace_={sizeof(fit),sizeof(fit)};
        Resize(blocks_,count_/block_entries+(count_%block_entries!=0));
        std::size_t total_components=0;
        for (std::size_t index=0;index<blocks_.size();++index) {
            auto& b=blocks_[index];b.begin=index*block_entries;
            b.count=std::min(block_entries,count_-b.begin);
            const auto& first=keys[b.begin];const auto& last=keys[b.begin+b.count-1];
            while (b.prefix_length<std::min(first.size(),last.size()) &&
                   first[b.prefix_length]==last[b.prefix_length]) ++b.prefix_length;
            b.prefix=prefixes_.size();Resize(prefixes_,Sum(prefixes_.size(),b.prefix_length));
            if (b.prefix_length) std::memcpy(prefixes_.data()+b.prefix,first.data(),b.prefix_length);
            for (std::size_t i=0;i<b.count;++i)
                b.max_suffix=std::max(b.max_suffix,keys[b.begin+i].size()-b.prefix_length);
            b.component=total_components;
            total_components=Sum(total_components,1+(b.max_suffix+3)/4);
        }
        Resize(components_,total_components);
        if (model_only_) Resize(valid_,count_/64+(count_%64!=0));
        for (const auto& b:blocks_) {
            fit.moments.fill(0);
            for (std::size_t i=0;i<b.count;++i) {
                const auto x=X(i,b.count);long double power=1;
                for (unsigned p=0;p<fit.moments.size();++p) { fit.moments[p]+=power;power*=x; }
            }
            const auto columns=1+(b.max_suffix+3)/4;
            for (std::size_t column=0;column<columns;++column) {
                Fit(keys,b,column,fit);
                auto& component=components_[b.component+column];
                unsigned width=0;
                if (!model_only_) for (std::size_t i=0;i<b.count;++i) {
                    const auto predicted=Predict(fit.coefficients.data(),degree_,X(i,b.count));
                    const auto delta=static_cast<std::int64_t>(Value(keys[b.begin+i],b,column))-predicted;
                    width=std::max(width,Width(Zigzag(delta)));
                }
                const auto residual=Bytes(b.count,width),raw=Bytes(b.count,32);
                component.raw=!model_only_ && Sum((degree_+1)*sizeof(double),residual)>=raw;
                component.width=static_cast<std::uint8_t>(component.raw ? 32 : width);
                if (!component.raw) {
                    component.parameters=parameters_.size();
                    Resize(parameters_,Sum(parameters_.size(),degree_+1));
                    std::copy_n(fit.coefficients.data(),degree_+1,parameters_.begin()+component.parameters);
                }
                if (!model_only_) {
                    const auto bytes=component.raw ? raw:residual;
                    component.payload=payload_.size();Resize(payload_,Sum(payload_.size(),bytes));
                    if (component.raw) raw_bytes_+=bytes;else residual_bytes_+=bytes;
                    for (std::size_t i=0;i<b.count;++i) {
                        const auto value=Value(keys[b.begin+i],b,column);
                        const auto encoded=component.raw ? std::uint64_t(value) :
                            Zigzag(static_cast<std::int64_t>(value)-
                                   Predict(fit.coefficients.data(),degree_,X(i,b.count)));
                        Put(component.payload,i,component.width,encoded);
                    }
                }
            }
        }
        if (model_only_) {
            std::string reconstructed;reconstructed.reserve(max_key_);
            workspace_+=Add(Memory{sizeof(reconstructed),sizeof(reconstructed)},StringHeap(reconstructed));
            Observe();
            for (std::size_t i=0;i<count_;++i) {
                if (Decode(i,reconstructed) && reconstructed==keys[i]) {
                    valid_[i/64]|=std::uint64_t{1}<<(i%64);++valid_count_;
                }
            }
        } else valid_count_=count_;
        Observe();workspace_={};
    }
    LearnedKeyModel(const LearnedKeyModel&)=delete;
    LearnedKeyModel& operator=(const LearnedKeyModel&)=delete;
    LearnedKeyModel(LearnedKeyModel&&)=default;
    LearnedKeyModel& operator=(LearnedKeyModel&&)=default;

    std::size_t size() const { return count_; }
    std::size_t block_count() const { return blocks_.size(); }
    std::size_t block_begin(std::size_t block) const { return blocks_.at(block).begin; }
    std::size_t block_end(std::size_t block) const { const auto& b=blocks_.at(block);return b.begin+b.count; }
    bool valid(std::size_t rank) const {
        return rank<count_ && (!model_only_ || (valid_[rank/64]&(std::uint64_t{1}<<(rank%64))));
    }
    const std::vector<std::uint64_t>& valid_words() const { return valid_; }
    bool reconstruct(std::size_t rank,std::string& output) const {
        if (!valid(rank)) return false;
        return Decode(rank,output);
    }
    std::size_t valid_entries() const { return valid_count_; }
    std::size_t model_parameter_bytes() const { return parameters_.size()*sizeof(double); }
    std::size_t residual_payload_bytes() const { return residual_bytes_; }
    std::size_t raw_payload_bytes() const { return raw_bytes_; }
    std::size_t literal_prefix_bytes() const { return prefixes_.size(); }
    Memory memory() const {
        Memory m{sizeof(*this),sizeof(*this)};
        m+=VectorMemory(blocks_);m+=VectorMemory(components_);m+=VectorMemory(parameters_);
        m+=VectorMemory(prefixes_);m+=VectorMemory(payload_);m+=VectorMemory(valid_);return m;
    }
    Memory construction_peak() const { return build_peak_; }
};

} // namespace exactkeys
