#pragma once

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace xsp {

struct ResolvedRegion {
    std::string input;          // raw user input (e.g. "xiamen", "厦门", "shanghai")
    std::string display_name;   // friendly display (e.g. "厦门 (福建)", "上海")
    std::string city;           // Chinese city match key (e.g. "厦门", or empty if province-level)
    std::string province;       // Chinese province match key (e.g. "福建", "上海")
    std::vector<std::string> nearby_provinces; // ordered geographic neighbors for T1 fallback & T2 priority
};

class RegionDb {
public:
    static std::string to_lower_ascii(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
            return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
        });
        return s;
    }

    static std::string trim(std::string s) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n'))
            s.erase(s.begin());
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
            s.pop_back();
        return s;
    }

    static std::string normalize_isp(const std::string& raw) {
        std::string s = to_lower_ascii(trim(raw));
        if (s.find("联通") != std::string::npos || s.find("unicom") != std::string::npos || s == "cu" || s == "lt") return "联通";
        if (s.find("移动") != std::string::npos || s.find("mobile") != std::string::npos || s == "cm" || s == "yd") return "移动";
        return "电信";
    }

    static ResolvedRegion resolve(const std::string& raw_input) {
        std::string in = trim(raw_input);
        if (in.empty()) in = "上海";
        std::string low = to_lower_ascii(in);

        struct Entry {
            const char* cn_name;
            const char* pinyin;
            const char* city;
            const char* province;
        };

        static const Entry kTable[] = {
            // Municipalities
            {"上海", "shanghai",  "上海", "上海"},
            {"北京", "beijing",   "北京", "北京"},
            {"天津", "tianjin",   "天津", "天津"},
            {"重庆", "chongqing", "重庆", "重庆"},

            // Fujian
            {"厦门", "xiamen",    "厦门", "福建"},
            {"福州", "fuzhou",    "福州", "福建"},
            {"泉州", "quanzhou",  "泉州", "福建"},
            {"福建", "fujian",    "",     "福建"},

            // Guangdong
            {"广州", "guangzhou", "广州", "广东"},
            {"深圳", "shenzhen",  "深圳", "广东"},
            {"佛山", "foshan",    "佛山", "广东"},
            {"东莞", "dongguan",  "东莞", "广东"},
            {"潮州", "chaozhou",  "潮州", "广东"},
            {"惠州", "huizhou",   "惠州", "广东"},
            {"珠海", "zhuhai",    "珠海", "广东"},
            {"广东", "guangdong", "",     "广东"},

            // Zhejiang
            {"杭州", "hangzhou",  "杭州", "浙江"},
            {"宁波", "ningbo",    "宁波", "浙江"},
            {"温州", "wenzhou",   "温州", "浙江"},
            {"嘉兴", "jiaxing",   "嘉兴", "浙江"},
            {"绍兴", "shaoxing",  "绍兴", "浙江"},
            {"浙江", "zhejiang",  "",     "浙江"},

            // Jiangsu
            {"南京", "nanjing",   "南京", "江苏"},
            {"苏州", "suzhou",    "苏州", "江苏"},
            {"无锡", "wuxi",      "无锡", "江苏"},
            {"常州", "changzhou", "常州", "江苏"},
            {"徐州", "xuzhou",    "徐州", "江苏"},
            {"江苏", "jiangsu",   "",     "江苏"},

            // Anhui
            {"合肥", "hefei",     "合肥", "安徽"},
            {"芜湖", "wuhu",      "芜湖", "安徽"},
            {"安徽", "anhui",     "",     "安徽"},

            // Shandong
            {"青岛", "qingdao",   "青岛", "山东"},
            {"济南", "jinan",     "济南", "山东"},
            {"烟台", "yantai",    "烟台", "山东"},
            {"山东", "shandong",  "",     "山东"},

            // Sichuan
            {"成都", "chengdu",   "成都", "四川"},
            {"四川", "sichuan",   "",     "四川"},

            // Hubei & Hunan & Jiangxi & Henan
            {"武汉", "wuhan",     "武汉", "湖北"},
            {"湖北", "hubei",     "",     "湖北"},
            {"长沙", "changsha",  "长沙", "湖南"},
            {"湖南", "hunan",     "",     "湖南"},
            {"南昌", "nanchang",  "南昌", "江西"},
            {"江西", "jiangxi",   "",     "江西"},
            {"郑州", "zhengzhou", "郑州", "河南"},
            {"河南", "henan",     "",     "河南"},

            // Shaanxi / North / Northeast / Southwest / South
            {"西安", "xian",      "西安", "陕西"},
            {"陕西", "shaanxi",   "",     "陕西"},
            {"石家庄", "shijiazhuang", "石家庄", "河北"},
            {"河北", "hebei",     "",     "河北"},
            {"太原", "taiyuan",   "太原", "山西"},
            {"山西", "shanxi",    "",     "山西"},
            {"沈阳", "shenyang",  "沈阳", "辽宁"},
            {"大连", "dalian",    "大连", "辽宁"},
            {"辽宁", "liaoning",  "",     "辽宁"},
            {"长春", "changchun", "长春", "吉林"},
            {"吉林", "jilin",     "",     "吉林"},
            {"哈尔滨", "harbin",  "哈尔滨", "黑龙江"},
            {"黑龙江", "heilongjiang", "", "黑龙江"},
            {"南宁", "nanning",   "南宁", "广西"},
            {"广西", "guangxi",   "",     "广西"},
            {"海口", "haikou",    "海口", "海南"},
            {"海南", "hainan",    "",     "海南"},
            {"昆明", "kunming",   "昆明", "云南"},
            {"云南", "yunnan",    "",     "云南"},
            {"贵阳", "guiyang",   "贵阳", "贵州"},
            {"贵州", "guizhou",   "",     "贵州"},
            {"兰州", "lanzhou",   "兰州", "甘肃"},
            {"甘肃", "gansu",     "",     "甘肃"},
            {"呼和浩特", "hohhot", "呼和浩特", "内蒙古"},
            {"内蒙古", "neimenggu", "",   "内蒙古"},
            {"乌鲁木齐", "urumqi", "乌鲁木齐", "新疆"},
            {"新疆", "xinjiang",  "",     "新疆"},
            {"银川", "yinchuan",  "银川", "宁夏"},
            {"宁夏", "ningxia",   "",     "宁夏"},
            {"西宁", "xining",    "西宁", "青海"},
            {"青海", "qinghai",   "",     "青海"},
            {"拉萨", "lhasa",     "拉萨", "西藏"},
            {"西藏", "xizang",    "",     "西藏"},
        };

        ResolvedRegion r;
        r.input = in;

        for (const auto& e : kTable) {
            if (in == e.cn_name || low == e.pinyin ||
                in.find(e.cn_name) != std::string::npos ||
                (low.size() >= 4 && low == e.pinyin)) {
                r.city = e.city;
                r.province = e.province;
                if (!r.city.empty() && r.city != r.province)
                    r.display_name = r.city + " (" + r.province + ")";
                else
                    r.display_name = r.province;
                r.nearby_provinces = nearby_for_province(r.province);
                return r;
            }
        }

        // Fallback: treat raw input as both city & province substring matcher
        r.city = in;
        r.province = in;
        r.display_name = in;
        r.nearby_provinces = {"上海", "广东", "北京", "浙江", "江苏", "湖北", "四川"};
        return r;
    }

private:
    static std::vector<std::string> nearby_for_province(const std::string& prov) {
        if (prov == "上海") return {"江苏", "浙江", "安徽", "福建", "广东", "北京", "湖北"};
        if (prov == "福建") return {"广东", "浙江", "上海", "江西", "江苏", "湖南", "湖北", "北京"};
        if (prov == "广东") return {"福建", "广西", "湖南", "江西", "上海", "浙江", "湖北", "北京"};
        if (prov == "浙江") return {"上海", "江苏", "福建", "安徽", "江西", "广东", "北京"};
        if (prov == "江苏") return {"上海", "浙江", "安徽", "山东", "湖北", "广东", "北京"};
        if (prov == "北京") return {"天津", "河北", "山东", "辽宁", "河南", "上海", "广东"};
        if (prov == "天津") return {"北京", "河北", "山东", "辽宁", "上海", "广东"};
        if (prov == "四川") return {"重庆", "湖北", "陕西", "贵州", "云南", "广东", "上海"};
        if (prov == "重庆") return {"四川", "湖北", "贵州", "湖南", "陕西", "广东", "上海"};
        if (prov == "湖北") return {"湖南", "江西", "安徽", "河南", "上海", "广东", "北京"};
        if (prov == "湖南") return {"湖北", "广东", "江西", "广西", "福建", "上海", "四川"};
        if (prov == "山东") return {"江苏", "河北", "北京", "天津", "河南", "上海", "广东"};
        if (prov == "安徽") return {"江苏", "上海", "浙江", "湖北", "江西", "河南", "广东"};
        if (prov == "江西") return {"福建", "浙江", "广东", "湖南", "湖北", "安徽", "上海"};
        if (prov == "河南") return {"湖北", "山东", "安徽", "河北", "陕西", "北京", "上海"};
        if (prov == "陕西") return {"河南", "四川", "湖北", "山西", "北京", "上海", "广东"};
        if (prov == "辽宁" || prov == "吉林" || prov == "黑龙江")
            return {"北京", "天津", "河北", "山东", "上海", "广东"};
        return {"上海", "广东", "北京", "浙江", "江苏", "湖北", "四川"};
    }
};

} // namespace xsp
