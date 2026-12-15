using System.Globalization;

namespace Atrium.Settings;

/// <summary>Hierarchical country / province / city gazetteer for Clock and Weather widgets.</summary>
internal sealed record WidgetCityEntry(
    string CountryEn,
    string CountryZh,
    string RegionEn,
    string RegionZh,
    string CityEn,
    string CityZh,
    double Lat,
    double Lon,
    string TimeZoneId)
{
    public string CountryName(bool chinese) => chinese ? CountryZh : CountryEn;
    public string RegionName(bool chinese) => chinese ? RegionZh : RegionEn;
    public string CityName(bool chinese) => chinese ? CityZh : CityEn;
}

internal static class WidgetLocations
{
    public static readonly IReadOnlyList<WidgetCityEntry> All =
    [
        // China — Municipalities & SARs (34 provincial-level divisions covered)
        new("China", "中国", "Beijing", "北京市", "Beijing", "北京", 39.9042, 116.4074, "China Standard Time"),
        new("China", "中国", "Shanghai", "上海市", "Shanghai", "上海", 31.2304, 121.4737, "China Standard Time"),
        new("China", "中国", "Tianjin", "天津市", "Tianjin", "天津", 39.0842, 117.2009, "China Standard Time"),
        new("China", "中国", "Chongqing", "重庆市", "Chongqing", "重庆", 29.5630, 106.5516, "China Standard Time"),
        new("China", "中国", "Hong Kong", "香港特别行政区", "Hong Kong", "香港", 22.3193, 114.1694, "China Standard Time"),
        new("China", "中国", "Macau", "澳門特别行政区", "Macau", "澳门", 22.1987, 113.5439, "China Standard Time"),

        // China — Provinces & Autonomous Regions
        new("China", "中国", "Hebei", "河北省", "Shijiazhuang", "石家庄", 38.0428, 114.5149, "China Standard Time"),
        new("China", "中国", "Hebei", "河北省", "Tangshan", "唐山", 39.6309, 118.1802, "China Standard Time"),
        new("China", "中国", "Hebei", "河北省", "Baoding", "保定", 38.8739, 115.4648, "China Standard Time"),
        new("China", "中国", "Hebei", "河北省", "Qinhuangdao", "秦皇岛", 39.9354, 119.6005, "China Standard Time"),

        new("China", "中国", "Shanxi", "山西省", "Taiyuan", "太原", 37.8706, 112.5489, "China Standard Time"),
        new("China", "中国", "Shanxi", "山西省", "Datong", "大同", 40.0768, 113.3001, "China Standard Time"),

        new("China", "中国", "Inner Mongolia", "内蒙古自治区", "Hohhot", "呼和浩特", 40.8424, 111.7490, "China Standard Time"),
        new("China", "中国", "Inner Mongolia", "内蒙古自治区", "Baotou", "包头", 40.6574, 109.8404, "China Standard Time"),

        new("China", "中国", "Liaoning", "辽宁省", "Shenyang", "沈阳", 41.8057, 123.4315, "China Standard Time"),
        new("China", "中国", "Liaoning", "辽宁省", "Dalian", "大连", 38.9140, 121.6147, "China Standard Time"),
        new("China", "中国", "Liaoning", "辽宁省", "Anshan", "鞍山", 41.1085, 122.9946, "China Standard Time"),

        new("China", "中国", "Jilin", "吉林省", "Changchun", "长春", 43.8171, 125.3235, "China Standard Time"),
        new("China", "中国", "Jilin", "吉林省", "Jilin City", "吉林", 43.8378, 126.5496, "China Standard Time"),

        new("China", "中国", "Heilongjiang", "黑龙江省", "Harbin", "哈尔滨", 45.8038, 126.5350, "China Standard Time"),
        new("China", "中国", "Heilongjiang", "黑龙江省", "Daqing", "大庆", 46.5877, 125.1031, "China Standard Time"),

        new("China", "中国", "Jiangsu", "江苏省", "Nanjing", "南京", 32.0603, 118.7969, "China Standard Time"),
        new("China", "中国", "Jiangsu", "江苏省", "Suzhou", "苏州", 31.2990, 120.5853, "China Standard Time"),
        new("China", "中国", "Jiangsu", "江苏省", "Wuxi", "无锡", 31.4912, 120.3119, "China Standard Time"),
        new("China", "中国", "Jiangsu", "江苏省", "Changzhou", "常州", 31.8112, 119.9741, "China Standard Time"),
        new("China", "中国", "Jiangsu", "江苏省", "Nantong", "南通", 31.9802, 120.8943, "China Standard Time"),
        new("China", "中国", "Jiangsu", "江苏省", "Xuzhou", "徐州", 34.2044, 117.2841, "China Standard Time"),
        new("China", "中国", "Jiangsu", "江苏省", "Yangzhou", "扬州", 32.3942, 119.4129, "China Standard Time"),

        new("China", "中国", "Zhejiang", "浙江省", "Hangzhou", "杭州", 30.2741, 120.1551, "China Standard Time"),
        new("China", "中国", "Zhejiang", "浙江省", "Ningbo", "宁波", 29.8683, 121.5440, "China Standard Time"),
        new("China", "中国", "Zhejiang", "浙江省", "Wenzhou", "温州", 27.9943, 120.6994, "China Standard Time"),
        new("China", "中国", "Zhejiang", "浙江省", "Shaoxing", "绍兴", 30.0303, 120.5802, "China Standard Time"),
        new("China", "中国", "Zhejiang", "浙江省", "Jiaxing", "嘉兴", 30.7468, 120.7555, "China Standard Time"),

        new("China", "中国", "Anhui", "安徽省", "Hefei", "合肥", 31.8206, 117.2272, "China Standard Time"),
        new("China", "中国", "Anhui", "安徽省", "Wuhu", "芜湖", 31.3529, 118.4331, "China Standard Time"),
        new("China", "中国", "Anhui", "安徽省", "Huaibei", "淮北", 33.9558, 116.7983, "China Standard Time"),

        new("China", "中国", "Fujian", "福建省", "Fuzhou", "福州", 26.0745, 119.2965, "China Standard Time"),
        new("China", "中国", "Fujian", "福建省", "Xiamen", "厦门", 24.4798, 118.0894, "China Standard Time"),
        new("China", "中国", "Fujian", "福建省", "Quanzhou", "泉州", 24.8741, 118.6757, "China Standard Time"),

        new("China", "中国", "Jiangxi", "江西省", "Nanchang", "南昌", 28.6829, 115.8582, "China Standard Time"),
        new("China", "中国", "Jiangxi", "江西省", "Ganzhou", "赣州", 25.8318, 114.9350, "China Standard Time"),
        new("China", "中国", "Jiangxi", "江西省", "Jiujiang", "九江", 29.7051, 116.0019, "China Standard Time"),

        new("China", "中国", "Shandong", "山东省", "Jinan", "济南", 36.6512, 117.1201, "China Standard Time"),
        new("China", "中国", "Shandong", "山东省", "Qingdao", "青岛", 36.0671, 120.3826, "China Standard Time"),
        new("China", "中国", "Shandong", "山东省", "Yantai", "烟台", 37.4638, 121.4479, "China Standard Time"),
        new("China", "中国", "Shandong", "山东省", "Weifang", "潍坊", 36.7069, 119.1619, "China Standard Time"),

        new("China", "中国", "Henan", "河南省", "Zhengzhou", "郑州", 34.7466, 113.6253, "China Standard Time"),
        new("China", "中国", "Henan", "河南省", "Luoyang", "洛阳", 34.6197, 112.4540, "China Standard Time"),
        new("China", "中国", "Henan", "河南省", "Kaifeng", "开封", 34.7971, 114.3076, "China Standard Time"),

        new("China", "中国", "Hubei", "湖北省", "Wuhan", "武汉", 30.5928, 114.3055, "China Standard Time"),
        new("China", "中国", "Hubei", "湖北省", "Yichang", "宜昌", 30.6919, 111.2865, "China Standard Time"),
        new("China", "中国", "Hubei", "湖北省", "Xiangyang", "襄阳", 32.0090, 112.1224, "China Standard Time"),

        new("China", "中国", "Hunan", "湖南省", "Changsha", "长沙", 28.2282, 112.9388, "China Standard Time"),
        new("China", "中国", "Hunan", "湖南省", "Zhuzhou", "株洲", 27.8274, 113.1338, "China Standard Time"),

        new("China", "中国", "Guangdong", "广东省", "Guangzhou", "广州", 23.1291, 113.2644, "China Standard Time"),
        new("China", "中国", "Guangdong", "广东省", "Shenzhen", "深圳", 22.5431, 114.0579, "China Standard Time"),
        new("China", "中国", "Guangdong", "广东省", "Zhuhai", "珠海", 22.2710, 113.5767, "China Standard Time"),
        new("China", "中国", "Guangdong", "广东省", "Dongguan", "东莞", 23.0207, 113.7518, "China Standard Time"),
        new("China", "中国", "Guangdong", "广东省", "Foshan", "佛山", 23.0215, 113.1214, "China Standard Time"),

        new("China", "中国", "Guangxi", "广西壮族自治区", "Nanning", "南宁", 22.8170, 108.3665, "China Standard Time"),
        new("China", "中国", "Guangxi", "广西壮族自治区", "Guilin", "桂林", 25.2736, 110.2902, "China Standard Time"),
        new("China", "中国", "Guangxi", "广西壮族自治区", "Liuzhou", "柳州", 24.3264, 109.4281, "China Standard Time"),

        new("China", "中国", "Hainan", "海南省", "Haikou", "海口", 20.0440, 110.1983, "China Standard Time"),
        new("China", "中国", "Hainan", "海南省", "Sanya", "三亚", 18.2528, 109.5119, "China Standard Time"),

        new("China", "中国", "Sichuan", "四川省", "Chengdu", "成都", 30.5728, 104.0668, "China Standard Time"),
        new("China", "中国", "Sichuan", "四川省", "Mianyang", "绵阳", 31.4675, 104.6791, "China Standard Time"),

        new("China", "中国", "Guizhou", "贵州省", "Guiyang", "贵阳", 26.6470, 106.6302, "China Standard Time"),
        new("China", "中国", "Guizhou", "贵州省", "Zunyi", "遵义", 27.7257, 106.9273, "China Standard Time"),

        new("China", "中国", "Yunnan", "云南省", "Kunming", "昆明", 24.8801, 102.8329, "China Standard Time"),
        new("China", "中国", "Yunnan", "云南省", "Dali", "大理", 25.6065, 100.2676, "China Standard Time"),
        new("China", "中国", "Yunnan", "云南省", "Lijiang", "丽江", 26.8550, 100.2277, "China Standard Time"),

        new("China", "中国", "Tibet", "西藏自治区", "Lhasa", "拉萨", 29.6500, 91.1000, "China Standard Time"),

        new("China", "中国", "Shaanxi", "陕西省", "Xi'an", "西安", 34.3416, 108.9398, "China Standard Time"),
        new("China", "中国", "Shaanxi", "陕西省", "Xianyang", "咸阳", 34.3296, 108.7090, "China Standard Time"),

        new("China", "中国", "Gansu", "甘肃省", "Lanzhou", "兰州", 36.0611, 103.8343, "China Standard Time"),
        new("China", "中国", "Qinghai", "青海省", "Xining", "西宁", 36.6171, 101.7782, "China Standard Time"),
        new("China", "中国", "Ningxia", "宁夏回族自治区", "Yinchuan", "银川", 38.4872, 106.2309, "China Standard Time"),
        new("China", "中国", "Xinjiang", "新疆维吾尔自治区", "Urumqi", "乌鲁木齐", 43.8256, 87.6168, "China Standard Time"),
        new("China", "中国", "Xinjiang", "新疆维吾尔自治区", "Kashgar", "喀什", 39.4704, 75.9897, "China Standard Time"),

        new("China", "中国", "Taiwan", "台湾省", "Taipei", "台北", 25.0330, 121.5654, "Taipei Standard Time"),
        new("China", "中国", "Taiwan", "台湾省", "Kaohsiung", "高雄", 22.6273, 120.3014, "Taipei Standard Time"),
        new("China", "中国", "Taiwan", "台湾省", "Taichung", "台中", 24.1477, 120.6736, "Taipei Standard Time"),

        // United States
        new("United States", "美国", "New York", "纽约州", "New York", "纽约", 40.7128, -74.0060, "Eastern Standard Time"),
        new("United States", "美国", "California", "加利福尼亚州", "Los Angeles", "洛杉矶", 34.0522, -118.2437, "Pacific Standard Time"),
        new("United States", "美国", "California", "加利福尼亚州", "San Francisco", "旧金山", 37.7749, -122.4194, "Pacific Standard Time"),
        new("United States", "美国", "California", "加利福尼亚州", "San Diego", "圣地亚哥", 32.7157, -117.1611, "Pacific Standard Time"),
        new("United States", "美国", "Illinois", "伊利诺伊州", "Chicago", "芝加哥", 41.8781, -87.6298, "Central Standard Time"),
        new("United States", "美国", "Washington", "华盛顿州", "Seattle", "西雅图", 47.6062, -122.3321, "Pacific Standard Time"),
        new("United States", "美国", "Massachusetts", "马萨诸塞州", "Boston", "波士顿", 42.3601, -71.0589, "Eastern Standard Time"),
        new("United States", "美国", "Texas", "得克萨斯州", "Austin", "奥斯汀", 30.2672, -97.7431, "Central Standard Time"),
        new("United States", "美国", "Texas", "得克萨斯州", "Houston", "休斯敦", 29.7604, -95.3698, "Central Standard Time"),
        new("United States", "美国", "Colorado", "科罗拉多州", "Denver", "丹佛", 39.7392, -104.9903, "Mountain Standard Time"),
        new("United States", "美国", "Florida", "佛罗里达州", "Miami", "迈阿密", 25.7617, -80.1918, "Eastern Standard Time"),
        new("United States", "美国", "Hawaii", "夏威夷州", "Honolulu", "檀香山", 21.3069, -157.8583, "Hawaiian Standard Time"),

        // Japan
        new("Japan", "日本", "Tokyo", "东京都", "Tokyo", "东京", 35.6762, 139.6503, "Tokyo Standard Time"),
        new("Japan", "日本", "Osaka", "大阪府", "Osaka", "大阪", 34.6937, 135.5023, "Tokyo Standard Time"),
        new("Japan", "日本", "Kyoto", "京都府", "Kyoto", "京都", 35.0116, 135.7681, "Tokyo Standard Time"),
        new("Japan", "日本", "Hokkaido", "北海道", "Sapporo", "札幌", 43.0618, 141.3545, "Tokyo Standard Time"),
        new("Japan", "日本", "Fukuoka", "福冈县", "Fukuoka", "福冈", 33.5904, 130.4017, "Tokyo Standard Time"),
        new("Japan", "日本", "Aichi", "爱知县", "Nagoya", "名古屋", 35.1815, 136.9066, "Tokyo Standard Time"),

        // United Kingdom
        new("United Kingdom", "英国", "England", "英格兰", "London", "伦敦", 51.5072, -0.1276, "GMT Standard Time"),
        new("United Kingdom", "英国", "England", "英格兰", "Manchester", "曼彻斯特", 53.4808, -2.2426, "GMT Standard Time"),
        new("United Kingdom", "英国", "Scotland", "苏格兰", "Edinburgh", "爱丁堡", 55.9533, -3.1883, "GMT Standard Time"),

        // South Korea
        new("South Korea", "韩国", "Seoul", "首尔特别市", "Seoul", "首尔", 37.5665, 126.9780, "Korea Standard Time"),
        new("South Korea", "韩国", "Busan", "釜山广域市", "Busan", "釜山", 35.1796, 129.0756, "Korea Standard Time"),

        // Singapore
        new("Singapore", "新加坡", "Singapore", "新加坡", "Singapore", "新加坡", 1.3521, 103.8198, "Singapore Standard Time"),

        // Canada
        new("Canada", "加拿大", "Ontario", "安大略省", "Toronto", "多伦多", 43.6532, -79.3832, "Eastern Standard Time"),
        new("Canada", "加拿大", "British Columbia", "不列颠哥伦比亚省", "Vancouver", "温哥华", 49.2827, -123.1207, "Pacific Standard Time"),
        new("Canada", "加拿大", "Quebec", "魁北克省", "Montreal", "蒙特利尔", 45.5017, -73.5673, "Eastern Standard Time"),

        // Australia
        new("Australia", "澳大利亚", "New South Wales", "新南威尔士州", "Sydney", "悉尼", -33.8688, 151.2093, "AUS Eastern Standard Time"),
        new("Australia", "澳大利亚", "Victoria", "维多利亚州", "Melbourne", "墨尔本", -37.8136, 144.9631, "AUS Eastern Standard Time"),
        new("Australia", "澳大利亚", "Queensland", "昆士兰州", "Brisbane", "布里斯班", -27.4705, 153.0260, "E. Australia Standard Time"),
        new("Australia", "澳大利亚", "Western Australia", "西澳大利亚州", "Perth", "珀斯", -31.9523, 115.8613, "W. Australia Standard Time"),

        // Europe
        new("Germany", "德国", "Berlin", "柏林州", "Berlin", "柏林", 52.5200, 13.4050, "W. Europe Standard Time"),
        new("Germany", "德国", "Bavaria", "巴伐利亚州", "Munich", "慕尼黑", 48.1351, 11.5820, "W. Europe Standard Time"),
        new("Germany", "德国", "Hesse", "黑森州", "Frankfurt", "法兰克福", 50.1109, 8.6821, "W. Europe Standard Time"),

        new("France", "法国", "Ile-de-France", "法兰西岛", "Paris", "巴黎", 48.8566, 2.3522, "Romance Standard Time"),
        new("France", "法国", "Auvergne-Rhone-Alpes", "奥弗涅-罗纳-阿尔卑斯", "Lyon", "里昂", 45.7640, 4.8357, "Romance Standard Time"),

        new("Italy", "意大利", "Lazio", "拉齐奥", "Rome", "罗马", 41.9028, 12.4964, "W. Europe Standard Time"),
        new("Italy", "意大利", "Lombardy", "伦巴第", "Milan", "米兰", 45.4642, 9.1900, "W. Europe Standard Time"),

        new("Spain", "西班牙", "Madrid", "马德里自治区", "Madrid", "马德里", 40.4168, -3.7038, "Romance Standard Time"),
        new("Spain", "西班牙", "Catalonia", "加泰罗尼亚", "Barcelona", "巴塞罗那", 41.3874, 2.1686, "Romance Standard Time"),

        new("Netherlands", "荷兰", "North Holland", "北荷兰省", "Amsterdam", "阿姆斯特丹", 52.3676, 4.9041, "W. Europe Standard Time"),
        new("Switzerland", "瑞士", "Zurich", "苏黎世州", "Zurich", "苏黎世", 47.3769, 8.5417, "W. Europe Standard Time"),

        // Eurasia / Middle East / South & SE Asia / Americas / Oceania
        new("Russia", "俄罗斯", "Moscow", "莫斯科", "Moscow", "莫斯科", 55.7558, 37.6173, "Russian Standard Time"),
        new("Russia", "俄罗斯", "Saint Petersburg", "圣彼得堡", "Saint Petersburg", "圣彼得堡", 59.9311, 30.3609, "Russian Standard Time"),
        new("India", "印度", "Delhi", "德里", "New Delhi", "新德里", 28.6139, 77.2090, "India Standard Time"),
        new("India", "印度", "Maharashtra", "马哈拉施特拉邦", "Mumbai", "孟买", 19.0760, 72.8777, "India Standard Time"),
        new("Thailand", "泰国", "Bangkok", "曼谷", "Bangkok", "曼谷", 13.7563, 100.5018, "SE Asia Standard Time"),
        new("Malaysia", "马来西亚", "Kuala Lumpur", "吉隆坡", "Kuala Lumpur", "吉隆坡", 3.1390, 101.6869, "Singapore Standard Time"),
        new("Vietnam", "越南", "Hanoi", "河内", "Hanoi", "河内", 21.0278, 105.8342, "SE Asia Standard Time"),
        new("Vietnam", "越南", "Ho Chi Minh City", "胡志明市", "Ho Chi Minh City", "胡志明市", 10.8231, 106.6297, "SE Asia Standard Time"),
        new("United Arab Emirates", "阿联酋", "Dubai", "迪拜", "Dubai", "迪拜", 25.2048, 55.2708, "Arabian Standard Time"),
        new("Turkey", "土耳其", "Istanbul", "伊斯坦布尔", "Istanbul", "伊斯坦布尔", 41.0082, 28.9784, "Turkey Standard Time"),
        new("Brazil", "巴西", "Sao Paulo", "圣保罗州", "São Paulo", "圣保罗", -23.5558, -46.6396, "E. South America Standard Time"),
        new("New Zealand", "新西兰", "Auckland", "奥克兰", "Auckland", "奥克兰", -36.8485, 174.7633, "New Zealand Standard Time"),
    ];

    public static IReadOnlyList<WidgetCityEntry> Countries() =>
        [.. All.DistinctBy(e => e.CountryEn, StringComparer.OrdinalIgnoreCase)];

    public static IReadOnlyList<WidgetCityEntry> Regions(string countryKey) =>
        [.. All.Where(e => MatchesName(e.CountryEn, e.CountryZh, countryKey))
               .DistinctBy(e => e.RegionEn, StringComparer.OrdinalIgnoreCase)];

    public static IReadOnlyList<WidgetCityEntry> Cities(string countryKey, string regionKey) =>
        [.. All.Where(e => MatchesName(e.CountryEn, e.CountryZh, countryKey) && MatchesName(e.RegionEn, e.RegionZh, regionKey))];

    public static WidgetCityEntry? FindEntry(string country, string region, string city)
    {
        if (string.IsNullOrWhiteSpace(city))
            return null;
        return All.FirstOrDefault(e =>
                   MatchesName(e.CityEn, e.CityZh, city) &&
                   (string.IsNullOrWhiteSpace(region) || MatchesName(e.RegionEn, e.RegionZh, region)) &&
                   (string.IsNullOrWhiteSpace(country) || MatchesName(e.CountryEn, e.CountryZh, country)));
    }

    public static IReadOnlyList<WidgetCityEntry> Search(string query, int maxResults = 24)
    {
        string q = query.Trim();
        if (q.Length == 0)
            return [];
        return [.. All
            .Select(e => (Entry: e, Score: MatchScore(e, q)))
            .Where(x => x.Score > 0)
            .OrderByDescending(x => x.Score)
            .ThenBy(x => x.Entry.CityEn, StringComparer.OrdinalIgnoreCase)
            .Take(maxResults)
            .Select(x => x.Entry)];
    }

    public static string FormatCoords(double lat, double lon) =>
        string.Format(CultureInfo.InvariantCulture, "{0:F4},{1:F4}", lat, lon);

    public static string? DisplayCity(BarSettings? s, bool chinese)
    {
        if (s == null || s.WidgetLocationMode != "manual" || string.IsNullOrWhiteSpace(s.WidgetLocationCity))
            return null;
        var entry = FindEntry(s.WidgetLocationCountry, s.WidgetLocationRegion, s.WidgetLocationCity);
        if (entry != null)
        {
            string localized = Loc.T(entry.CityEn);
            return chinese && string.Equals(localized, entry.CityEn, StringComparison.Ordinal) ? entry.CityZh : localized;
        }
        return Loc.T(s.WidgetLocationCity.Trim());
    }

    public static string FormatSummary(BarSettings s, bool chinese, string autoLabel)
    {
        if (s.WidgetLocationMode != "manual" || string.IsNullOrWhiteSpace(s.WidgetLocationCity))
            return autoLabel;
        var entry = FindEntry(s.WidgetLocationCountry, s.WidgetLocationRegion, s.WidgetLocationCity);
        if (entry != null)
        {
            string c = entry.CountryName(chinese);
            string r = entry.RegionName(chinese);
            string city = entry.CityName(chinese);
            return string.Equals(r, city, StringComparison.OrdinalIgnoreCase) ? $"{c} · {city}" : $"{c} · {r} · {city}";
        }
        return s.WidgetLocationCity.Trim();
    }

    public static DateTime ResolvePreviewTime(BarSettings? s, DateTime utcNow, DateTime fallbackLocal,
                                              int? cachedUtcOffsetSeconds = null)
    {
        var utc = DateTime.SpecifyKind(utcNow, DateTimeKind.Utc);
        if (s == null || s.WidgetLocationMode != "manual" || string.IsNullOrWhiteSpace(s.WidgetLocationTimezone))
        {
            if (s?.WidgetLocationMode == "manual" && string.IsNullOrWhiteSpace(s.WidgetLocationTimezone) &&
                cachedUtcOffsetSeconds is int offsetSeconds)
            {
                return utc.AddSeconds(offsetSeconds);
            }
            try
            {
                return TimeZoneInfo.ConvertTimeFromUtc(utc, TimeZoneInfo.Local);
            }
            catch (Exception e) when (e is TimeZoneNotFoundException or InvalidTimeZoneException)
            {
                return fallbackLocal;
            }
        }
        try
        {
            return TimeZoneInfo.ConvertTimeFromUtc(utc, TimeZoneInfo.FindSystemTimeZoneById(s.WidgetLocationTimezone));
        }
        catch (Exception e) when (e is TimeZoneNotFoundException or InvalidTimeZoneException)
        {
            return fallbackLocal;
        }
    }

    private static bool MatchesName(string en, string zh, string value)
    {
        string v = value.Trim();
        return v.Length > 0 &&
               (string.Equals(en, v, StringComparison.OrdinalIgnoreCase) || string.Equals(zh, v, StringComparison.OrdinalIgnoreCase));
    }

    private static int MatchScore(WidgetCityEntry e, string q)
    {
        if (string.Equals(e.CityEn, q, StringComparison.OrdinalIgnoreCase) || string.Equals(e.CityZh, q, StringComparison.OrdinalIgnoreCase))
            return 100;
        if (e.CityEn.StartsWith(q, StringComparison.OrdinalIgnoreCase) || e.CityZh.StartsWith(q, StringComparison.OrdinalIgnoreCase))
            return 80;
        if (e.CityEn.Contains(q, StringComparison.OrdinalIgnoreCase) || e.CityZh.Contains(q, StringComparison.OrdinalIgnoreCase))
            return 60;
        if (e.RegionEn.Contains(q, StringComparison.OrdinalIgnoreCase) || e.RegionZh.Contains(q, StringComparison.OrdinalIgnoreCase))
            return 40;
        if (e.CountryEn.Contains(q, StringComparison.OrdinalIgnoreCase) || e.CountryZh.Contains(q, StringComparison.OrdinalIgnoreCase))
            return 20;
        return 0;
    }
}
