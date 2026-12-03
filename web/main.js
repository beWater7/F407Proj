  const sidebar = document.getElementById('sidebar');
  const menuBtn = document.getElementById('menuBtn');
  let wifiTimer = null;

  if (menuBtn && sidebar) {
    menuBtn.addEventListener('click', () => {
      sidebar.classList.toggle('open');
    });
  }

  function showPage(id) {
    document.querySelectorAll('.page').forEach(p => {
      p.classList.add('hidden');
      p.hidden = true;
    });
    const page = document.getElementById(id);
    page.classList.remove('hidden');
    page.hidden = false;
    document.querySelectorAll('.nav-btn').forEach(btn => {
      if (btn.getAttribute('data-page') === id) btn.setAttribute('aria-current', 'page');
      else btn.removeAttribute('aria-current');
    });
    if (sidebar) sidebar.classList.remove('open');
    if (id === 'wifi' && typeof loadWifiForm === 'function') {
      loadWifiForm();
    }
    if (id === 'wifi' && typeof loadWifiScan === 'function') {
      loadWifiScan();
    }
    if (id === 'wifi' && typeof loadWifiStatus === 'function') {
      loadWifiStatus();
      if (!wifiTimer) wifiTimer = setInterval(loadWifiStatus, 3000);
    } else if (wifiTimer) {
      clearInterval(wifiTimer);
      wifiTimer = null;
    }
    if (id === 'term' && typeof startTerm === 'function') {
      startTerm();
    }
    if (id === 'logs' && typeof loadLogs === 'function') {
      loadLogs(0);
      loadLogStats();
    }
    if (id === 'home' && typeof loadTasks === 'function') {
      loadTasks();
    }
    if (window.boardShowcase) {
      if (id === 'home') window.boardShowcase.start();
      else window.boardShowcase.stop();
    }
  }
  if (typeof Chart !== 'undefined') {
    const chartPlugins = [
      Chart.LineElement, Chart.PointElement, Chart.LinearScale,
      Chart.TimeScale, Chart.Title, Chart.Tooltip, Chart.Legend
    ];
    if (typeof ChartStreaming !== 'undefined') chartPlugins.unshift(ChartStreaming);
    if (typeof ChartDataLabels !== 'undefined') chartPlugins.push(ChartDataLabels);
    Chart.register.apply(Chart, chartPlugins);
  }
  // 用数组缓存最近24小时数据
  const cpuHistory = [];
  const timeLabels = [];

  // 更新间隔（毫秒），比如 1分钟=60000ms, 30秒=30000ms
  let updateIntervalMs = 60000; // 默认每分钟更新一次
  let currentCPUValue = 0;
  function formatUptime(uptime) {
    const timeParts = uptime.split(':');  // 拆分时间字符串
    const hours = parseInt(timeParts[0], 10);
    const minutes = parseInt(timeParts[1], 10);
    const seconds = parseInt(timeParts[2], 10);
    return hours * 3600 + minutes * 60 + seconds;  // 转换为秒
  }
  // 更新系统信息：天气与 CPU/MEM/uptime 解耦，缺天气不影响其它字段
	function updateSystem() {
	  fetch('/protocol/system/info')
		.then(r => r.json())
    .then(d => {
      if (!d || !d.data) {
        throw new Error("数据缺失");
      }

      const data = d.data;

      if (data.uptime) {
        document.getElementById('upTime').textContent = '运行时间: ' + data.uptime;
      }
      if (data.systime) {
        document.getElementById('systemTime').textContent = '系统时间: ' + data.systime;
      }
      const ipEl = document.getElementById('ipAddr');
      if (ipEl) {
        ipEl.textContent = 'IP: ' + (data.ip || '--');
      }

      // 天气可选：空字符串 / 无字段时显示占位，不抛错
      const weatherEl = document.getElementById('weather');
      const tempEl = document.getElementById('temperature');
      if (weatherEl && tempEl) {
        const weather = (typeof data.weather === 'string') ? data.weather.trim() : '';
        const hasWeather = weather.length > 0;
        const hasTemp = typeof data.temperature === 'number';

        if (hasWeather) {
          const weatherEmojiMap = {
            '晴': '☀️',
            '雨': '🌧️',
            '雪': '❄️',
            '多云': '☁️',
            '雷阵雨': '⛈️'
          };
          let emoji = '☁️';
          for (const key in weatherEmojiMap) {
            if (weather.includes(key)) {
              emoji = weatherEmojiMap[key];
              break;
            }
          }
          weatherEl.textContent = `${emoji} ${weather}`;
          tempEl.textContent = hasTemp ? `${data.temperature}°C` : `--°C`;
        } else {
          weatherEl.textContent = '☁️ --';
          tempEl.textContent = '--°C';
        }
      }

      // CPU/MEM 独立更新（temperature===0 / weather==="" 时不再被短路）
      if (typeof data.cpu_usage === 'number' && typeof data.mem_usage === 'number') {
        if (cpuMemChart) {
          cpuMemChart.data.datasets[0].data = [data.cpu_usage, data.mem_usage];
          cpuMemChart.update();
        }
        currentCPUValue = data.cpu_usage;
      }

      // 模块状态（ETH / ESP8266 / UART）交给板卡动画
      if (data.modules && window.boardShowcase && window.boardShowcase.setModules) {
        window.boardShowcase.setModules(data.modules);
      }
    })
    .catch(err => {
      console.error('获取系统数据错误:', err);
      document.getElementById('upTime').textContent = '运行时间: ...';
      document.getElementById('systemTime').textContent = '系统时间: ...';
    });
	}

	// 定时更新
    setInterval(updateSystem, 5000);
	updateSystem();

    // ==================== 任务检测 ====================
    function taskEsc(s) {
      return String(s == null ? '' : s).replace(/[&<>"]/g, function (c) {
        return { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c];
      });
    }

    function taskKb(bytes) {
      var n = Number(bytes) || 0;
      return n >= 1024 ? (n / 1024).toFixed(1) + 'K' : n + 'B';
    }

    function renderTaskColumn(listId, tasks, key, showStack) {
      var el = document.getElementById(listId);
      if (!el) return;
      var top = tasks.slice().sort(function (a, b) {
        return (Number(b[key]) || 0) - (Number(a[key]) || 0);
      }).slice(0, 8);
      if (top.length === 0) {
        el.innerHTML = '<p class="hint">暂无数据</p>';
        return;
      }
      var max = 1;
      top.forEach(function (t) {
        var v = Number(t[key]) || 0;
        if (v > max) max = v;
      });
      el.innerHTML = top.map(function (t) {
        var v = Math.max(0, Math.min(100, Number(t[key]) || 0));
        var w = v > 0 ? Math.max(2, Math.round(v * 100 / max)) : 0;
        var label = v + '%';
        if (showStack) {
          label += ' (' + taskKb(t.stack_used) + ' / ' + taskKb(t.stack_size) + ')';
        }
        return '<div class="task-row">' +
          '<span class="task-name" title="' + taskEsc(t.name) + '">' + taskEsc(t.name) + '</span>' +
          '<span class="task-track"><i class="task-bar" style="width:' + w + '%"></i></span>' +
          '<span class="task-val">' + label + '</span>' +
          '</div>';
      }).join('');
    }

    function loadTasks() {
      var home = document.getElementById('home');
      if (home && home.classList.contains('hidden')) return;
      fetch('/protocol/system/tasks', { cache: 'no-store' })
        .then(function (r) {
          if (!r.ok) throw new Error('HTTP ' + r.status);
          return r.json();
        })
        .then(function (j) {
          var tasks = (j && j.data && Array.isArray(j.data.tasks)) ? j.data.tasks : [];
          tasks = tasks.filter(function (t) {
            return t && t.name !== 'IDLE' && t.name !== 'Tmr Svc';
          });
          renderTaskColumn('taskCpuList', tasks, 'cpu', false);
          renderTaskColumn('taskMemList', tasks, 'stack_pct', true);
        })
        .catch(function () {
          var c = document.getElementById('taskCpuList');
          var m = document.getElementById('taskMemList');
          if (c) c.innerHTML = '<p class="hint">读取失败</p>';
          if (m) m.innerHTML = '<p class="hint">读取失败</p>';
        });
    }

    setInterval(loadTasks, 5000);
    loadTasks();

    // ==================== 天气地区 ====================
    const WEATHER_CITIES = [
      { name: '自动', lat: '', lon: '' },
      { name: '杭州', lat: '30.25', lon: '120.16' },
      { name: '北京', lat: '39.90', lon: '116.40' },
      { name: '上海', lat: '31.23', lon: '121.47' },
      { name: '深圳', lat: '22.54', lon: '114.06' },
      { name: '广州', lat: '23.13', lon: '113.26' },
      { name: '成都', lat: '30.57', lon: '104.07' },
      { name: '武汉', lat: '30.59', lon: '114.30' },
      { name: '西安', lat: '34.34', lon: '108.94' },
      { name: '南京', lat: '32.06', lon: '118.80' },
      { name: '重庆', lat: '29.56', lon: '106.55' },
      { name: '苏州', lat: '31.30', lon: '120.58' },
      { name: '天津', lat: '39.08', lon: '117.20' },
      { name: '青岛', lat: '36.07', lon: '120.38' },
      { name: '厦门', lat: '24.48', lon: '118.09' }
    ];

    function renderWeatherCities(selected) {
      const sel = document.getElementById('weatherCitySelect');
      if (!sel) return;
      sel.innerHTML = '';
      WEATHER_CITIES.forEach(function (c) {
        const opt = document.createElement('option');
        opt.value = c.name;
        opt.textContent = c.name;
        sel.appendChild(opt);
      });
      if (selected) {
        let found = false;
        for (let i = 0; i < sel.options.length; i++) {
          if (sel.options[i].value === selected) { found = true; break; }
        }
        if (!found) {
          const opt = document.createElement('option');
          opt.value = selected;
          opt.textContent = selected;
          sel.appendChild(opt);
        }
        sel.value = selected;
      }
    }

    function loadWeatherLocation() {
      fetch('/protocol/system/weather', { cache: 'no-store' })
        .then(function (r) { return r.json(); })
        .then(function (j) {
          const d = (j && j.data) ? j.data : {};
          renderWeatherCities(d.city || '杭州');
        })
        .catch(function () { renderWeatherCities('杭州'); });
    }

    function setWeatherCity(name) {
      const c = WEATHER_CITIES.find(function (x) { return x.name === name; });
      if (!c) return;
      const payload = { data: { city: c.name } };
      if (c.lat && c.lon) {
        payload.data.lat = c.lat;
        payload.data.lon = c.lon;
      }
      fetch('/protocol/system/weather', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(payload)
      }).catch(function () {});
    }

    loadWeatherLocation();

    // 升级状态:当前运行槽 / 目标槽(裁包与后续差分升级的依据)
    function otaHintText(dt) {
      const running = 'APP' + dt.active_app;
      let where;
      if (dt.dual === 0) {
        where = '单槽 ' + running + '，升级会覆盖。';
      } else {
        where = '当前 ' + running + ' → APP' + dt.target_slot + '，起不来可回退。';
      }
      const last = (dt.staging_len && dt.staging_len > 0)
        ? (' 暂存 ' + dt.staging_len + 'B。')
        : '';
      return where + last;
    }

    function updateOtaStatus() {
      return fetch('/protocol/system/ota', { cache: 'no-store' })
        .then(r => r.json())
        .then(d => {
          const el = document.getElementById('otaStatusHint');
          if (!d || !d.data || !d.data.active_app) {
            if (el) el.textContent = '升级状态读取失败';
            return '';
          }
          const text = otaHintText(d.data);
          if (el) el.textContent = text;
          return text;
        })
        .catch(() => {
          const el = document.getElementById('otaStatusHint');
          if (el) el.textContent = '升级状态读取失败';
          return '';
        });
    }
    updateOtaStatus();

    // 文件上传 / 设备升级：带进度条的 POST
    function fmtBytes(n) {
      if (n < 1024) return n + ' B';
      if (n < 1048576) return (n / 1024).toFixed(1) + ' KB';
      return (n / 1048576).toFixed(2) + ' MB';
    }

    function setProgress(barEl, textEl, loaded, total, phase) {
      const pct = total ? Math.min(100, Math.round((loaded * 100) / total)) : 0;
      if (barEl) barEl.style.width = pct + '%';
      if (textEl) {
        if (phase === 'process') {
          textEl.textContent = '上传完成，设备处理中…';
        } else {
          textEl.textContent = pct + '%  (' + fmtBytes(loaded) + ' / ' + fmtBytes(total) + ')';
        }
      }
    }

    function postWithProgress(url, body, contentType, onProgress, opts) {
      return new Promise((resolve, reject) => {
        const xhr = new XMLHttpRequest();
        xhr.open('POST', url);
        if (contentType) {
          xhr.setRequestHeader('Content-Type', contentType);
        }
        xhr.timeout = 10 * 60 * 1000;
        xhr.upload.onprogress = function (e) {
          if (e.lengthComputable && onProgress) {
            onProgress(e.loaded, e.total, 'upload');
          }
        };
        let uploadSent = false;
        xhr.upload.onload = function () {
          uploadSent = true;
          if (onProgress) {
            const total = (body && body.size) ? body.size : 0;
            onProgress(total, total, 'process');
          }
        };
        xhr.onload = function () {
          if (xhr.status >= 200 && xhr.status < 300) {
            resolve({ status: xhr.status, text: xhr.responseText });
          } else {
            reject(new Error('HTTP ' + xhr.status + ': ' + String(xhr.responseText || '').slice(0, 200)));
          }
        };
        xhr.onerror = function () {
          if (uploadSent && opts && opts.rebootOnDrop) resolve({ status: 0, text: '', reboot: true });
          else reject(new Error('网络错误'));
        };
        xhr.ontimeout = function () {
          if (uploadSent && opts && opts.rebootOnDrop) resolve({ status: 0, text: '', reboot: true });
          else reject(new Error('上传超时'));
        };
        xhr.send(body);
      });
    }

    // ==================== 升级：设备固件 / 网页资源 ====================
    let upgradeMode = 'device';

    function setUpgradeMode(mode) {
      upgradeMode = (mode === 'web') ? 'web' : 'device';
      document.querySelectorAll('.upgrade-mode .seg-btn').forEach(function (btn) {
        btn.classList.toggle('active', btn.getAttribute('data-mode') === upgradeMode);
      });
      const hint = document.getElementById('upgradeModeHint');
      const btn = document.getElementById('upgradeBtn');
      const ota = document.getElementById('otaStatusHint');
      if (upgradeMode === 'web') {
        if (hint) hint.textContent = '上传 web.bin；只更新网页资源，完成后刷新页面即可。';
        if (btn) btn.textContent = '上传网页';
        if (ota) ota.classList.add('hidden');
      } else {
        if (hint) hint.textContent = '上传 upg.bin / upg_web.bin；完成后设备自动重启。';
        if (btn) btn.textContent = '升级设备';
        if (ota) ota.classList.remove('hidden');
      }
    }

    function autoSelectUpgradeMode(file) {
      if (!file) return;
      const name = (file.name || '').toLowerCase();
      if (name.indexOf('web') !== -1) {
        setUpgradeMode('web');
      } else if (name.indexOf('upg') !== -1) {
        setUpgradeMode('device');
      }
    }

    document.getElementById('upgradeFile').addEventListener('change', function () {
      autoSelectUpgradeMode(this.files[0]);
    });

    // 数据导出：分页拉取后在浏览器端生成文件，避开服务端大响应
    document.getElementById('exportButton').addEventListener('click', () => {
      exportLogs();
    });


    function waitDeviceBack(respEl, textEl, btn) {
      respEl.textContent = '固件已交给设备。它会写入存储并重启，网页会断开一会儿，这不是失败。';
      let n = 0;
      const tick = function () {
        n += 1;
        fetch('/protocol/system/info', { cache: 'no-store' })
          .then(function (r) { if (!r.ok) throw new Error('http'); return r.json(); })
          .then(function () {
            return new Promise(function (resolve, reject) {
              setTimeout(function () {
                fetch('/protocol/system/info', { cache: 'no-store' })
                  .then(function (r) { if (!r.ok) throw new Error('http'); return r.json(); })
                  .then(resolve)
                  .catch(reject);
              }, 3000);
            });
          })
          .then(function () {
            return updateOtaStatus();
          })
          .then(function (hint) {
            respEl.textContent = '设备已重新上线。' + (hint || '');
            if (textEl) textEl.textContent = '完成';
            btn.disabled = false;
            if (typeof updateSystem === 'function') updateSystem();
          })
          .catch(function () {
            if (n >= 40) {
              respEl.textContent = '还没有连上设备。请确认板子已经起来，然后刷新页面再看当前槽位。';
              btn.disabled = false;
              return;
            }
            respEl.textContent = '设备正在重启… 连接断开是预期现象（' + n + '）';
            setTimeout(tick, 2000);
          });
      };
      setTimeout(tick, 6000);
    }

    // 统一升级：设备固件走 /upgrade（重启），网页资源走 /upload（不重启）
    document.getElementById('upgradeForm').addEventListener('submit', e => {
      e.preventDefault();
      const file = document.getElementById('upgradeFile').files[0];
      if (!file) return alert('请选择文件！');

      if (upgradeMode === 'device' && !/\.bin$/i.test(file.name)) {
        if (!confirm('建议上传 upg.bin（由 genUpgBin.py 生成）。仍要继续？')) return;
      }

      const respEl = document.getElementById('upgradeResponse');
      const wrap = document.getElementById('upgradeProgressWrap');
      const bar = document.getElementById('upgradeProgressBar');
      const text = document.getElementById('upgradeProgressText');
      const btn = document.getElementById('upgradeBtn');
      wrap.classList.remove('hidden');
      bar.style.width = '0%';
      setProgress(bar, text, 0, file.size, 'upload');
      respEl.textContent = '上传中… ' + file.name + ' (' + fmtBytes(file.size) + ')';
      btn.disabled = true;

      if (upgradeMode === 'web') {
        const formData = new FormData();
        formData.append('file', file);
        postWithProgress('/protocol/system/upload', formData, null,
          function (loaded, total, phase) {
            setProgress(bar, text, loaded, total, phase);
          })
          .then(function (res) {
            let msg = res.text || '上传完成';
            try { msg = JSON.stringify(JSON.parse(res.text), null, 2); } catch (err) { /* 原样显示 */ }
            respEl.textContent = msg + '\n\n网页资源已更新，请按 Ctrl+F5 刷新页面。';
            setProgress(bar, text, file.size, file.size, 'upload');
          })
          .catch(function (err) {
            respEl.textContent = '上传没有完成：' + err.message;
          })
          .finally(function () {
            btn.disabled = false;
          });
        return;
      }

      postWithProgress('/protocol/system/upgrade?totalSize=' + file.size, file,
        'application/octet-stream',
        function (loaded, total, phase) {
          setProgress(bar, text, loaded, total, phase);
          if (phase === 'process') {
            respEl.textContent = '上传完成，设备正在写入 Flash…';
          }
        },
        { rebootOnDrop: true })
        .then(function (res) {
          if (!res.reboot && res.text) {
            let j = null;
            try { j = JSON.parse(res.text); } catch (err) { j = null; }
            if (j && j.status && j.status !== 200) {
              throw new Error(j.errorMsg || JSON.stringify(j));
            }
          }
          setProgress(bar, text, file.size, file.size, 'process');
          waitDeviceBack(respEl, text, btn);
        }).catch(function (err) {
          respEl.textContent = '升级没有完成：' + err.message;
          btn.disabled = false;
        });
    });

    // ==================== 请求调试（GET / POST） ====================
    let requestMethod = 'GET';

    function setRequestMethod(method) {
      requestMethod = (method === 'POST') ? 'POST' : 'GET';
      document.querySelectorAll('.seg [data-method]').forEach(function (btn) {
        btn.classList.toggle('active', btn.getAttribute('data-method') === requestMethod);
      });
      const data = document.getElementById('reqData');
      if (data) {
        data.classList.toggle('hidden', requestMethod !== 'POST');
      }
    }

    document.getElementById('apiRequestForm').addEventListener('submit', function (e) {
      e.preventDefault();
      const url = document.getElementById('reqUrl').value.trim();
      const out = document.getElementById('reqResponse');
      if (!url) return;
      out.textContent = '请求中…';
      const opts = { cache: 'no-store' };
      if (requestMethod === 'POST') {
        opts.method = 'POST';
        opts.headers = { 'Content-Type': 'application/json' };
        opts.body = (document.getElementById('reqData').value || '').trim() || '{}';
      }
      fetch(url, opts)
        .then(function (r) {
          return r.text().then(function (text) {
            return { status: r.status, text: text };
          });
        })
        .then(function (res) {
          let body = res.text;
          try {
            body = JSON.stringify(JSON.parse(res.text), null, 2);
          } catch (err) { /* 非 JSON 原样显示 */ }
          out.textContent = 'HTTP ' + res.status + '\n' + body;
        })
        .catch(function (err) {
          out.textContent = '错误: ' + err;
        });
    });

    setRequestMethod('GET');

    // CPU/MEM 柱状图
    const ctx = document.getElementById('cpuMemChart').getContext('2d');
    const cpuMemChart = new Chart(ctx, {
      type: 'bar',
      data: {
        labels: ['CPU', '内存'],
        datasets: [{
          label: '占用率 (%)',
          data: [0, 0],
          backgroundColor: ["#38bdf8", "#34d399"],
          barPercentage: 0.7,        // 单个柱子的宽度比例
          categoryPercentage: 0.8    // 整个类别的宽度比例
        }]
      },
      options: {
        scales: {
          x: {
            ticks: { color: "#ccc" },
            grid: { color: "rgba(255,255,255,0.1)" }
          },
          y: {
            beginAtZero: true,
            max: 100,
            ticks: { color: "#ccc" },
            grid: { color: "rgba(255,255,255,0.1)" }
          }
        },
        responsive: true,
        plugins: {
          legend: { display: false },
          datalabels: {
            color: "#fff",       // 显示的文字颜色
            anchor: "end",       // 锚点（柱子顶端）
            align: "end",        // 文字对齐到柱子外面
            offset: -8,         // 负值让文字移到柱子顶部上方
            formatter: (val) => val + "%"   // 显示百分号
          }
        }
      },
      plugins: [ChartDataLabels]  // 注册插件
    });

    // 最近24小时CPU折线图
    const cpuLineCtx = document.getElementById('cpuLineChart').getContext('2d');
    const cpuLineChart = new Chart(cpuLineCtx, {
      type: 'line',
      data: {
      datasets: [{
                  label: 'CPU %',
                  borderColor: '#7dd3fc',
                  backgroundColor: 'rgba(56,189,248,0.16)',
                  fill: true,
                  tension: 0.2,
                  data: [], // 不用提前填充，实时滚动
                  pointRadius: 0.001,      // 点半径，改小点
                  pointHoverRadius: 6,   // 鼠标悬停时点的大小
                  pointHitRadius: 40,       // 👈 大范围检测（重要！）
              }]
          },
          options: {
              responsive: true,
              animation: false,
              interaction: {
                //mode: 'nearest',
                mode: 'index',
                intersect: false
              },
              scales: {
                  x: {
                      type: 'realtime',
                      realtime: {
                          duration: 6 * 60 * 60 * 1000, // 最近6小时
                          refresh:  5 * 60 * 1000,       // 每分钟更新一次
                          delay: 0,                      // 延迟显示
                          pause: false,
                          //frameRate: 30, // 图表刷新帧率
                          //scrollX: true,  // 👈 让图往右增长而不是左滑
                          onRefresh: function(chart) {
                              //反转时间
                              const now = Date.now();

                              chart.data.datasets[0].data.push({
                                  //x: Date.now(),
                                  x: now,
                                  y: currentCPUValue,
                                  //displayTime: new Date(now).toLocaleTimeString()
                              });
                              // 保留最近24小时的数据
                              const cutoff = now - 6*60*60*1000;
                              chart.data.datasets[0].data = chart.data.datasets[0].data.filter(p => p.x >= cutoff);
                              // 反转时间轴方向：让最旧的数据在左，当前时间在右
                              const min = cutoff;
                              const max = now;
                              chart.options.scales.x.realtime.min = min;
                              chart.options.scales.x.realtime.max = max;
                              // 保存到 localStorage
                              localStorage.setItem('cpuData', JSON.stringify(chart.data.datasets[0].data));
                            }
                      },
                      time: {
                        //unit: 'minute', // 👈 强制以分钟为刻度单位
                        unit: 'hour', // 👈 强制以分钟为刻度单位
                        stepSize: 1,   // 👈 每10分钟一个刻度（可调成 1、5、15 等）
                        displayFormats: {
                          minute: 'HH:mm'  // 显示小时:分钟
                        },
                        tooltipFormat: 'MMM d, HH:mm'
                      },
                      ticks: {
                        color: '#ccc',
                        maxTicksLimit: 6,   // 限制显示6个刻度
                        autoSkip: true,
                        maxRotation: 0,
                        minRotation: 0
                      },
                      title: { display: true, text: '时间', color: '#ccc' },
                      reverse: true  // 反转 x 轴
                  },
                  y: {
                    beginAtZero: true,
                    suggestedMin: 0,
                    suggestedMax: 100,
                    title: { display: true, text: 'CPU %', color: '#ccc' },
                    ticks: { color: '#ccc' }
                  }
              },
              plugins: {
                legend: { display: false },
                datalabels: { display: false }, //禁止在点上显示坐标值
                    tooltip: {
                      enabled: true,
                      mode: 'nearest',
                      intersect: false,
                      callbacks: {
                        title: function(context) {
                            // 从 context[0].parsed.x 获取时间戳
                            const timestamp = context[0].parsed.x;
                            return new Date(timestamp).toLocaleString();
                        },
                        label: function(context) {
                            // 从 context.parsed.y 获取值
                            return `CPU: ${context.parsed.y.toFixed(2)}%`;
                        }
                      }
                    }
              }
          }
      });
    // 页面加载时恢复数据
    const savedData = JSON.parse(localStorage.getItem('cpuData') || '[]');
    cpuLineChart.data.datasets[0].data = savedData;
    cpuLineChart.update();

    // 监听保存按钮的点击事件
    document.getElementById('saveBtn').addEventListener('click', function() {
      const ssid = document.getElementById('ssid').value.trim();
      const psk = document.getElementById('password').value;
      const msg = document.getElementById('wifiSaveMsg');
      const dhcpEl = document.getElementById('wifiDhcp');
      const dhcp = dhcpEl ? dhcpEl.checked : true;
      const ipEl = document.getElementById('wifiStaticIp');
      const gwEl = document.getElementById('wifiStaticGw');
      const maskEl = document.getElementById('wifiStaticMask');
      const dnsEl = document.getElementById('wifiStaticDns');
      const ip = ipEl ? ipEl.value.trim() : '';
      const gw = gwEl ? gwEl.value.trim() : '';
      const mask = maskEl ? maskEl.value.trim() : '';
      const dns = dnsEl ? dnsEl.value.trim() : '';

      if (!ssid) {
        return alert('请填写 SSID！');
      }
      if (ssid.length > 32) {
        return alert('SSID 最长 32 字节');
      }
      if (psk.length > 0 && psk.length < 8) {
        return alert('Wi-Fi 密码至少 8 位（开放网络请留空）');
      }
      if (psk.length > 63) {
        return alert('密码最长 63 字节');
      }
      if (!dhcp && (!ip || !gw || !mask)) {
        return alert('静态 IP 需要填写 IP、网关和掩码');
      }

      const req = { ssid: ssid, dhcp: dhcp, ip: ip, gw: gw, mask: mask, dns: dns };
      if (psk) {
        req.psk = psk;
      }
      const data = { data: req };

      if (msg) {
        msg.textContent = '正在下发...';
      }
      fetch('/protocol/wifi/config', {
        method: 'POST',
        headers: {
          'Content-Type': 'application/json'
        },
        body: JSON.stringify(data)
      })
        .then(response => response.text().then(text => ({ ok: response.ok, status: response.status, text })))
        .then(({ ok, status, text }) => {
          let parsed = null;
          try { parsed = text ? JSON.parse(text) : null; } catch (e) { parsed = null; }
          if (!ok || (parsed && parsed.status && parsed.status !== 200)) {
            const em = (parsed && parsed.errorMsg) ? parsed.errorMsg : ('HTTP ' + status);
            throw new Error(em);
          }
          if (msg) {
            msg.textContent = '配置已受理，正在连接 AP...';
          }
          const poll = (left) => {
            if (left <= 0) {
              if (msg) msg.textContent = '等待超时，请看串口日志';
              return;
            }
            fetch('/protocol/wifi/config')
              .then(r => r.json())
              .then(j => {
                const d = (j && j.data) ? j.data : {};
                if (typeof updateWifiStatus === 'function') updateWifiStatus(d);
                const st = d.state || '';
                if (st === 'ok') {
                  if (msg) msg.textContent = '已连接 AP: ' + (d.ssid || '') +
                    (d.ip ? ('  IP ' + d.ip) : '');
                  return;
                }
                if (st === 'fail') {
                  if (msg) msg.textContent = '连接失败: ' + (d.error || '');
                  return;
                }
                if (msg) msg.textContent = '状态: ' + (st || 'pending');
                setTimeout(() => poll(left - 1), 1000);
              })
              .catch(() => setTimeout(() => poll(left - 1), 1000));
          };
          poll(30);
        })
        .catch(error => {
          if (msg) {
            msg.textContent = '错误: ' + error.message;
          }
        });
    });

  function loadWifiStatus() {
    if (typeof updateWifiStatus !== 'function') return;
    fetch('/protocol/wifi/config', { cache: 'no-store' })
      .then(function (r) { return r.json(); })
      .then(function (j) { updateWifiStatus((j && j.data) ? j.data : j); })
      .catch(function () {});
  }

  function renderWifiAps(aps) {
    const ul = document.getElementById('wifiScanList');
    if (!ul) return;
    ul.textContent = '';
    (aps || []).forEach(function (ap) {
      const li = document.createElement('li');
      const btn = document.createElement('button');
      const name = document.createElement('span');
      const meta = document.createElement('span');
      const bars = document.createElement('span');
      btn.type = 'button';
      btn.className = 'ap';
      name.textContent = (ap.ssid && ap.ssid.length) ? ap.ssid : '(隐藏)';
      meta.textContent = (ap.rssi != null ? (ap.rssi + ' dBm') : '')
        + (ap.auth ? ('  ' + ap.auth) : '')
        + (ap.ch ? ('  ch ' + ap.ch) : '');
      bars.className = 'signal-bars ap-bars';
      for (let bi = 0; bi < 4; bi++) bars.appendChild(document.createElement('i'));
      if (typeof setSignalBars === 'function') {
        setSignalBars(bars, ap.rssi == null ? -999 : ap.rssi);
      }
      btn.appendChild(name);
      btn.appendChild(meta);
      btn.appendChild(bars);
      btn.addEventListener('click', function () {
        const ssidEl = document.getElementById('ssid');
        if (!ssidEl || !ap.ssid) return;
        ssidEl.value = ap.ssid;
        const pskEl = document.getElementById('password');
        if (pskEl) pskEl.focus();
      });
      li.appendChild(btn);
      ul.appendChild(li);
    });
  }

  function loadWifiScan() {
    fetch('/protocol/wifi/scan', { cache: 'no-store' })
      .then(function (r) { return r.json(); })
      .then(function (j) {
        const d = (j && j.data) ? j.data : {};
        if (d.aps) renderWifiAps(d.aps);
      })
      .catch(function () {});
  }

  function pollWifiScan(left) {
    fetch('/protocol/wifi/scan', { cache: 'no-store' })
      .then(function (r) { return r.json(); })
      .then(function (j) {
        const d = (j && j.data) ? j.data : {};
        const msg = document.getElementById('wifiScanMsg');
        const btn = document.getElementById('wifiScanBtn');
        if (d.aps) renderWifiAps(d.aps);
        if (d.state === 'busy' && left > 0) {
          if (msg) msg.textContent = '正在扫描...';
          setTimeout(function () { pollWifiScan(left - 1); }, 500);
          return;
        }
        if (btn) btn.disabled = false;
        if (!msg) return;
        if (d.state === 'fail') msg.textContent = '扫描失败' + (d.error ? (': ' + d.error) : '');
        else if (d.state === 'disabled') msg.textContent = '未编译 ESP8266';
        else msg.textContent = '扫到 ' + ((d.aps && d.aps.length) || 0) + ' 个，点一条填入 SSID';
      })
      .catch(function () {
        if (left > 0) setTimeout(function () { pollWifiScan(left - 1); }, 500);
        else {
          const btn = document.getElementById('wifiScanBtn');
          if (btn) btn.disabled = false;
        }
      });
  }

  const wifiScanBtn = document.getElementById('wifiScanBtn');
  if (wifiScanBtn) {
    wifiScanBtn.addEventListener('click', function () {
      const msg = document.getElementById('wifiScanMsg');
      wifiScanBtn.disabled = true;
      if (msg) msg.textContent = '正在扫描...';
      fetch('/protocol/wifi/scan', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: '{}'
      })
        .then(function (r) { return r.json(); })
        .then(function () { pollWifiScan(30); })
        .catch(function (e) {
          wifiScanBtn.disabled = false;
          if (msg) msg.textContent = '扫描失败: ' + e;
        });
    });
  }

  /* 网页终端：按键搭在取输出的同一次请求里。普通字符先画上，服务端回显到了再对上。
   * 缓冲还有（more）就马上再取；空闲才隔 100ms，避免空转打满 httpd。 */
  let termOn = false;
  let termSeq = 0;
  let termBusy = false;
  let termText = '';
  let termCr = false;
  let termEsc = '';
  let termKeys = '';
  let termOptimistic = '';
  let termTimer = 0;
  let termFail = 0;
  const termDec = new TextDecoder('utf-8');

  function termNote(line) {
    termCr = false;
    termEsc = '';
    termOptimistic = '';
    if (termText && termText.charAt(termText.length - 1) !== '\n') termText += '\n';
    termText += line + '\n';
  }

  function termPush(ch) {
    if (termEsc || ch === '\u001b') {
      termEsc += ch;
      if (termEsc === '\u001b') return;
      if (termEsc.charAt(1) !== '[') {
        termEsc = '';
        return;
      }
      const last = termEsc.charCodeAt(termEsc.length - 1);
      if (termEsc.length > 2 && last >= 0x40 && last <= 0x7e) termEsc = '';
      if (termEsc.length > 16) termEsc = '';
      return;
    }
    if (ch === '\r') {
      termCr = true;
      return;
    }
    if (ch === '\n') {
      termText += '\n';
      termCr = false;
      return;
    }
    if (termCr) {
      const i = termText.lastIndexOf('\n');
      termText = termText.slice(0, i + 1);
      termCr = false;
    }
    if (ch === '\b' || ch === '\u007f') {
      if (termText.length && termText.charAt(termText.length - 1) !== '\n') {
        termText = termText.slice(0, -1);
      }
      return;
    }
    if (ch === '\t') {
      termText += '    ';
      return;
    }
    if (ch < ' ') return;
    termText += ch;
  }

  function termRender() {
    const screen = document.getElementById('termScreen');
    if (!screen) return;
    if (termText.length > 12000) termText = termText.slice(-8000);
    screen.textContent = termText + termOptimistic;
    screen.scrollTop = screen.scrollHeight;
  }

  /* 服务端回显和本地预显对上就收进正式文本。对不上说明 shell 在重画，丢掉预显。
   * 颜色控制序列中间的字节不对预显，避免把 ESC 参数当成按键回显吃掉。 */
  function termApply(s) {
    for (const ch of s) {
      if (termEsc) {
        termPush(ch);
        continue;
      }
      if (termOptimistic && termOptimistic.charAt(0) === ch) {
        termOptimistic = termOptimistic.slice(1);
      } else if (termOptimistic) {
        termOptimistic = '';
      }
      termPush(ch);
    }
  }

  function termSchedule(ms) {
    if (termTimer) {
      clearTimeout(termTimer);
      termTimer = 0;
    }
    termTimer = setTimeout(function () {
      termTimer = 0;
      termPoll();
    }, ms);
  }

  function termKick() {
    if (!termOn || termBusy) return;
    termSchedule(0);
  }

  function termSend(s) {
    if (!s) return;
    let preview = '';
    for (const ch of s) {
      if (ch >= ' ' && ch !== '\u007f') preview += ch;
    }
    if (preview) {
      termOptimistic += preview;
      termRender();
    }
    termKeys += s;
    termKick();
  }

  function termPoll() {
    if (!termOn || termBusy) return;
    termBusy = true;
    const text = termKeys.slice(0, 64);
    termKeys = termKeys.slice(text.length);
    const body = { seq: termSeq };
    if (text) body.text = text;
    let ok = false;
    let got = 0;
    let more = false;
    fetch('/protocol/telnet/out', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      cache: 'no-store',
      body: JSON.stringify(body)
    }).then(function (r) { return r.json(); }).then(function (j) {
      const d = (j && j.data) ? j.data : {};
      ok = true;
      termFail = 0;
      if (typeof d.seq === 'number') termSeq = d.seq;
      if (d.busy && text) termKeys = text + termKeys;
      if (d.skipped) termNote('……更早的输出已被盖掉');
      more = !!d.more;
      if (d.hex && d.hex.length >= 2) {
        const bytes = [];
        for (let i = 0; i + 1 < d.hex.length; i += 2) {
          const v = parseInt(d.hex.substr(i, 2), 16);
          if (!isNaN(v)) bytes.push(v);
        }
        got = bytes.length;
        if (got) termApply(termDec.decode(new Uint8Array(bytes), { stream: true }));
      }
      termRender();
    }).catch(function () {
      termFail++;
      if (text) termKeys = text + termKeys;
    }).then(function () {
      termBusy = false;
      let delay = 100;
      if (!ok) delay = Math.min(400, 50 * termFail);
      else if (more || termKeys.length) delay = 0;
      else if (text || got) delay = 20;
      termSchedule(delay);
    });
  }

  function startTerm() {
    const screen = document.getElementById('termScreen');
    if (screen) screen.focus();
    if (termOn) return;
    termOn = true;
    termPoll();
  }

  function termPageOn() {
    const page = document.getElementById('term');
    return page && !page.classList.contains('hidden');
  }

  document.addEventListener('keydown', function (ev) {
    if (!termPageOn()) return;
    const t = ev.target;
    if (t && (t.tagName === 'INPUT' || t.tagName === 'TEXTAREA')) return;
    let s = null;
    if (ev.key === 'Enter') s = '\r';
    else if (ev.key === 'Backspace') s = '\b';
    else if (ev.key === 'Tab') s = '\t';
    else if (ev.key === 'ArrowUp') s = '\x1b[A';
    else if (ev.key === 'ArrowDown') s = '\x1b[B';
    else if (ev.key === 'ArrowRight') s = '\x1b[C';
    else if (ev.key === 'ArrowLeft') s = '\x1b[D';
    else if (ev.key === 'Escape') s = '\x1b';
    else if (ev.ctrlKey && (ev.key === 'c' || ev.key === 'C')) s = '\x03';
    else if (!ev.ctrlKey && !ev.metaKey && !ev.altKey && ev.key.length === 1) s = ev.key;
    if (s == null) return;
    ev.preventDefault();
    termSend(s);
  });

  document.addEventListener('paste', function (ev) {
    if (!termPageOn()) return;
    const text = (ev.clipboardData && ev.clipboardData.getData('text')) || '';
    if (!text) return;
    ev.preventDefault();
    const norm = text.replace(/\r\n/g, '\r').replace(/\n/g, '\r');
    for (let i = 0; i < norm.length; i += 48) termSend(norm.slice(i, i + 48));
  });




/* ==================== 设备日志 ==================== */
var LOG_PAGE_SIZE = 20;
var logState = { type: 'all', offset: 0, total: 0 };

function logTypeLabel(t) {
  if (t === 'event') return '事件';
  if (t === 'operation') return '操作';
  if (t === 'exception') return '异常';
  return t || '?';
}

function logTypeClass(t) {
  if (t === 'event') return 'log-badge log-ev';
  if (t === 'operation') return 'log-badge log-op';
  if (t === 'exception') return 'log-badge log-exc';
  return 'log-badge';
}

function renderLogRows(items) {
  var tb = document.getElementById('logTableBody');
  if (!tb) return;
  tb.innerHTML = '';
  if (!items || items.length === 0) {
    var tr0 = document.createElement('tr');
    var td0 = document.createElement('td');
    td0.colSpan = 4;
    td0.className = 'hint';
    td0.textContent = '暂无日志';
    tr0.appendChild(td0);
    tb.appendChild(tr0);
    return;
  }
  items.forEach(function (it) {
    var tr = document.createElement('tr');

    var tdTime = document.createElement('td');
    tdTime.className = 'log-time';
    tdTime.textContent = it.time || '';

    var tdType = document.createElement('td');
    var badge = document.createElement('span');
    badge.className = logTypeClass(it.type);
    badge.textContent = logTypeLabel(it.type);
    tdType.appendChild(badge);

    var tdMod = document.createElement('td');
    tdMod.className = 'log-mod';
    tdMod.textContent = it.mod || '';

    var tdMsg = document.createElement('td');
    tdMsg.className = 'log-msg';
    tdMsg.textContent = it.msg || '';

    tr.appendChild(tdTime);
    tr.appendChild(tdType);
    tr.appendChild(tdMod);
    tr.appendChild(tdMsg);
    tb.appendChild(tr);
  });
}

function updateLogPager() {
  var info = document.getElementById('logPageInfo');
  var prev = document.getElementById('logPrev');
  var next = document.getElementById('logNext');
  var total = logState.total || 0;
  var start = total ? (logState.offset + 1) : 0;
  var end = Math.min(logState.offset + LOG_PAGE_SIZE, total);
  if (info) info.textContent = total ? (start + '-' + end + ' / ' + total) : '共 0 条';
  if (prev) prev.disabled = (logState.offset <= 0);
  if (next) next.disabled = (logState.offset + LOG_PAGE_SIZE >= total);
}

function loadLogs(offset, retry) {
  logState.offset = (typeof offset === 'number' && offset >= 0) ? offset : 0;
  var tb = document.getElementById('logTableBody');
  if (tb) {
    tb.innerHTML = '<tr><td colspan="4" class="hint">加载中…</td></tr>';
  }
  fetch('/protocol/logManage/query', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    cache: 'no-store',
    body: JSON.stringify({
      type: logState.type,
      offset: logState.offset,
      limit: LOG_PAGE_SIZE
    })
  }).then(function (r) {
    return r.json();
  }).then(function (j) {
    var d = (j && j.data) ? j.data : {};
    logState.total = d.total || 0;
    logState.offset = d.offset || 0;
    renderLogRows(d.items || []);
    updateLogPager();
  }).catch(function (e) {
    if (!retry) {
      setTimeout(function () { loadLogs(logState.offset, true); }, 500);
      return;
    }
    if (tb) {
      tb.innerHTML = '<tr><td colspan="4" class="hint">加载失败: ' + e + '</td></tr>';
    }
  });
}

function setLogType(t) {
  logState.type = t;
  var sel = document.getElementById('logTypeSelect');
  if (sel && sel.value !== t) {
    sel.value = t;
  }
  loadLogs(0);
}

function logPage(dir) {
  var n = logState.offset + dir * LOG_PAGE_SIZE;
  if (n < 0) return;
  if (dir > 0 && n >= logState.total) return;
  loadLogs(n);
}

function loadLogStats() {
  var el = document.getElementById('logStats');
  fetch('/protocol/logManage/stats', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    cache: 'no-store',
    body: '{}'
  }).then(function (r) {
    return r.json();
  }).then(function (j) {
    var d = (j && j.data) ? j.data : {};
    if (el) {
      el.textContent = '事件 ' + (d.event || 0) +
        ' / 操作 ' + (d.operation || 0) +
        ' / 异常 ' + (d.exception || 0);
    }
  }).catch(function () {});
}

function resetLogs() {
  if (!confirm('清空设备上的全部日志？')) return;
  fetch('/protocol/logManage/reset', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    cache: 'no-store',
    body: '{}'
  }).then(function () {
    loadLogs(0);
    loadLogStats();
  }).catch(function (e) {
    alert('清空失败: ' + e);
  });
}

/* 分页拉取全部日志，在浏览器端拼成文本下载（服务端 /export 受 TCP 发送窗口限制） */
function exportLogs() {
  var all = [];
  var offset = 0;
  var total = 1;

  function step() {
    if (offset >= total) {
      finish();
      return;
    }
    fetch('/protocol/logManage/query', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      cache: 'no-store',
      body: JSON.stringify({ type: 'all', offset: offset, limit: 20 })
    }).then(function (r) {
      if (!r.ok) throw new Error('HTTP ' + r.status);
      return r.json();
    }).then(function (j) {
      var d = (j && j.data) ? j.data : {};
      var items = d.items || [];
      total = d.total || 0;
      all = all.concat(items);
      if (items.length === 0) {
        finish();
        return;
      }
      offset += items.length;
      step();
    }).catch(function (e) {
      alert('导出失败: ' + e);
    });
  }

  function finish() {
    var text = all.map(function (it) {
      return (it.time || '') + '[' + logTypeLabel(it.type) + '][' +
        (it.mod || '') + '] ' + (it.msg || '');
    }).join('\r\n') + '\r\n';
    var blob = new Blob([text], { type: 'text/plain;charset=utf-8' });
    var url = URL.createObjectURL(blob);
    var a = document.createElement('a');
    a.href = url;
    a.download = 'system.log';
    document.body.appendChild(a);
    a.click();
    a.remove();
    URL.revokeObjectURL(url);
  }

  step();
}

/* ==================== 野火霸天虎 · Canvas 伪 3D ==================== */
(function initBoardShowcase() {
  var canvas = document.getElementById('boardCanvas');
  if (!canvas || !canvas.getContext) return;

  var ctx = canvas.getContext('2d');
  var BOARD_W = 440, BOARD_D = 270, BOARD_T = 18;
  var CAM_DIST = 980, FOCAL = 880;
  var yaw = -0.62, pitch = 0.50;
  var dragging = false, lastX = 0, lastY = 0;
  var autoSpin = false;
  var velYaw = 0, velPitch = 0;
  var reduced = !!(window.matchMedia && window.matchMedia('(prefers-reduced-motion: reduce)').matches);
  var cssW = 0, cssH = 0, dpr = 1, zoom = 1;
  var ox = 0, oy = 0;
  var rafId = 0, lastT = 0;

  var P = [];
  function box(cx, cy, z0, w, d, h, top, side) {
    P.push({ cx: cx, cy: cy, z0: z0, w: w, d: d, h: h, top: top, side: side || top });
  }

  /* PCB */
  box(0, 0, -BOARD_T, BOARD_W, BOARD_D, BOARD_T, '#0f1a2b', '#0a111d');
  /* 主控 / 外设 / 接口 / 按键 / 排针 */
  box(-30, -12, 0, 96, 96, 18, '#1d283b', '#121a28');
  box(-30, -12, 18, 34, 34, 1.4, '#2b3850', '#1b2537');
  /* ESP8266 模块（绿色小模块 + 屏蔽罩） */
  box(54, -96, 0, 80, 46, 6, '#123a2f', '#0b261f');
  box(48, -102, 6, 42, 30, 7, '#2c3648', '#1a2231');
  box(-120, 66, 0, 54, 40, 11, '#182233', '#101827');
  box(42, 64, 0, 36, 36, 10, '#182233', '#101827');
  box(-138, -88, 0, 28, 28, 9, '#182233', '#101827');
  box(124, 54, 0, 32, 26, 9, '#182233', '#101827');
  box(-188, 74, 0, 30, 44, 22, '#8a99ac', '#5d6b7e');
  box(174, -96, 0, 54, 46, 30, '#2c3749', '#1b2432');
  box(176, 20, 0, 42, 56, 12, '#8d99ab', '#66717f');
  box(-72, 108, 0, 26, 26, 14, '#b23a48', '#7c2530');
  box(-22, 108, 0, 26, 26, 14, '#2f6fb8', '#1f4f85');
  /* UART 模块（蓝色小模块 + 4 针） */
  box(-192, -30, 0, 46, 30, 5, '#15304a', '#0d2133');
  for (var ui = 0; ui < 4; ui++) {
    box(-208 + ui * 10, -12, 5, 7, 8, 5, '#c9a24a', '#8a6d2f');
  }
  box(-152, -12, 0, 26, 26, 13, '#3b4457', '#252d3c');
  box(92, 0, 0, 20, 20, 11, '#3b4457', '#252d3c');
  for (var hi = 0; hi < 12; hi++) {
    var hx = -160 + hi * 29;
    box(hx, -126, 0, 10, 15, 9, '#c9a24a', '#8a6d2f');
    box(hx, 126, 0, 10, 15, 9, '#c9a24a', '#8a6d2f');
  }

  var traces = [
    [[-30, -60], [-30, -102], [-108, -102], [-108, -124]],
    [[-30, 36], [-30, 84], [42, 84], [42, 82]],
    [[16, -12], [64, -12], [64, -57]],
    [[-78, -12], [-120, -12], [-120, 46]],
    [[-30, -60], [16, -60], [16, -80]],
    [[64, -57], [64, -80]],
    [[-120, 66], [-120, 84], [-72, 84], [-72, 101]],
    [[42, 82], [92, 82], [92, 20]],
    [[-152, -12], [-152, -60], [-138, -60]],
    [[92, -12], [124, -12], [124, 41]],
    [[-188, 96], [-188, 120], [-160, 120]],
    [[174, -73], [174, -40], [124, -40]]
  ];

  var leds = [
    { x: -120, y: 116, c: '#34d399', off: 0.0, base: 3.5 }
  ];

  var holes = [[-190, -120], [190, -120], [-190, 120], [190, 120]];

  /* 模块状态：网页每 5 秒通过 system/info 更新一次，计数器变化用于闪烁 */
  var modState = {
    eth: { link: 1, up: 1, rx: 0, tx: 0, lastRx: 0, lastTx: 0, activeUntil: 0 },
    wifi: { state: 'unknown' },
    uart: { rx: 0, tx: 0, lastRx: 0, lastTx: 0, activeUntil: 0 }
  };

  function setModules(m) {
    if (!m) return;
    var now = performance.now();
    if (m.eth) {
      modState.eth.link = m.eth.link ? 1 : 0;
      modState.eth.up = m.eth.up ? 1 : 0;
      var erx = Number(m.eth.rx) || 0;
      var etx = Number(m.eth.tx) || 0;
      if (modState.eth.link &&
          (erx !== modState.eth.lastRx || etx !== modState.eth.lastTx)) {
        modState.eth.activeUntil = now + 1600;
      }
      modState.eth.lastRx = erx;
      modState.eth.lastTx = etx;
    }
    if (m.wifi && typeof m.wifi.state === 'string') {
      modState.wifi.state = m.wifi.state;
    }
    if (m.uart) {
      var urx = Number(m.uart.rx) || 0;
      var utx = Number(m.uart.tx) || 0;
      if (urx !== modState.uart.lastRx || utx !== modState.uart.lastTx) {
        modState.uart.activeUntil = now + 1600;
      }
      modState.uart.lastRx = urx;
      modState.uart.lastTx = utx;
    }
  }

  function rgb(hex) {
    var n = parseInt(hex.slice(1), 16);
    return [(n >> 16) & 255, (n >> 8) & 255, n & 255];
  }

  function mix(hex, k) {
    var c = rgb(hex);
    return 'rgb(' + Math.round(c[0] * k) + ',' +
      Math.round(c[1] * k) + ',' + Math.round(c[2] * k) + ')';
  }

  function hexA(hex, a) {
    var c = rgb(hex);
    return 'rgba(' + c[0] + ',' + c[1] + ',' + c[2] + ',' + a + ')';
  }

  function rot(x, y, z) {
    var cy = Math.cos(yaw), sy = Math.sin(yaw);
    var cp = Math.cos(pitch), sp = Math.sin(pitch);
    var x1 = x * cy + z * sy;
    var z1 = -x * sy + z * cy;
    var y2 = y * cp - z1 * sp;
    var z2 = y * sp + z1 * cp;
    return { x: x1, y: y2, z: z2 };
  }

  function proj(p) {
    var dz = CAM_DIST - p.z;
    if (dz < 80) dz = 80;
    var s = FOCAL / dz * zoom;
    return { x: ox + p.x * s, y: oy + p.y * s, s: s, z: p.z };
  }

  var FACES = [
    { idx: [0, 1, 3, 2], top: false },
    { idx: [4, 5, 7, 6], top: true },
    { idx: [0, 1, 5, 4], top: false },
    { idx: [2, 3, 7, 6], top: false },
    { idx: [0, 2, 6, 4], top: false },
    { idx: [1, 3, 7, 5], top: false }
  ];

  function drawPart(p, castShadow) {
    var x0 = p.cx - p.w / 2, x1 = p.cx + p.w / 2;
    var y0 = p.cy - p.d / 2, y1 = p.cy + p.d / 2;
    var z0 = p.z0, z1 = p.z0 + p.h;
    var v = [
      rot(x0, y0, z0), rot(x1, y0, z0), rot(x0, y1, z0), rot(x1, y1, z0),
      rot(x0, y0, z1), rot(x1, y0, z1), rot(x0, y1, z1), rot(x1, y1, z1)
    ];
    var sv = v.map(proj);
    if (castShadow) {
      ctx.save();
      ctx.translate(3.2 * zoom, 4.2 * zoom);
      ctx.beginPath();
      ctx.moveTo(sv[0].x, sv[0].y);
      ctx.lineTo(sv[1].x, sv[1].y);
      ctx.lineTo(sv[3].x, sv[3].y);
      ctx.lineTo(sv[2].x, sv[2].y);
      ctx.closePath();
      ctx.fillStyle = 'rgba(0,0,0,0.38)';
      ctx.fill();
      ctx.restore();
    }
    var faces = [];
    for (var f = 0; f < FACES.length; f++) {
      var cfg = FACES[f];
      var a = v[cfg.idx[0]], b = v[cfg.idx[1]], c = v[cfg.idx[2]];
      var ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z;
      var wx = c.x - a.x, wy = c.y - a.y, wz = c.z - a.z;
      var nx = uy * wz - uz * wy;
      var ny = uz * wx - ux * wz;
      var nz = ux * wy - uy * wx;
      var nl = Math.sqrt(nx * nx + ny * ny + nz * nz) || 1;
      nx /= nl; ny /= nl; nz /= nl;
      var ndl = nx * -0.32 + ny * -0.42 + nz * 0.86;
      var k = 0.45 + 0.55 * Math.max(0, ndl);
      var zAvg = 0;
      for (var q = 0; q < 4; q++) zAvg += v[cfg.idx[q]].z;
      faces.push({
        pts: [sv[cfg.idx[0]], sv[cfg.idx[1]], sv[cfg.idx[2]], sv[cfg.idx[3]]],
        depth: zAvg / 4,
        color: mix(cfg.top ? p.top : p.side, k)
      });
    }
    faces.sort(function (a, b) { return a.depth - b.depth; });
    for (var i = 0; i < faces.length; i++) {
      var fc = faces[i];
      ctx.beginPath();
      ctx.moveTo(fc.pts[0].x, fc.pts[0].y);
      for (var j = 1; j < 4; j++) ctx.lineTo(fc.pts[j].x, fc.pts[j].y);
      ctx.closePath();
      ctx.fillStyle = fc.color;
      ctx.fill();
      ctx.strokeStyle = 'rgba(255,255,255,0.045)';
      ctx.lineWidth = 0.6;
      ctx.stroke();
    }
  }

  function lineOnBoard(pts, color, width) {
    ctx.beginPath();
    for (var i = 0; i < pts.length; i++) {
      var q = proj(rot(pts[i][0], pts[i][1], 0.8));
      if (i === 0) ctx.moveTo(q.x, q.y);
      else ctx.lineTo(q.x, q.y);
    }
    ctx.strokeStyle = color;
    ctx.lineWidth = width;
    ctx.stroke();
  }

  function boardText(text, bx, by, size, color) {
    var n = rot(0, 0, 1);
    if (n.z < 0.2) return;
    var p0 = proj(rot(bx, by, 0.9));
    var px = proj(rot(bx + 1, by, 0.9));
    var py = proj(rot(bx, by + 1, 0.9));
    var ax = px.x - p0.x, ay = px.y - p0.y;
    var bx2 = py.x - p0.x, by2 = py.y - p0.y;
    if (Math.abs(ax * by2 - ay * bx2) < 0.0001) return;
    ctx.save();
    ctx.transform(ax, ay, bx2, by2, p0.x, p0.y);
    ctx.font = '600 ' + size + 'px "Segoe UI", "PingFang SC", sans-serif';
    ctx.fillStyle = color;
    ctx.textAlign = 'left';
    ctx.textBaseline = 'middle';
    ctx.fillText(text, 0, 0);
    ctx.restore();
  }

  function traceParticle(pts, t) {
    var seg = Math.min(pts.length - 2, Math.floor(t * (pts.length - 1)));
    var f = t * (pts.length - 1) - seg;
    var x = pts[seg][0] + (pts[seg + 1][0] - pts[seg][0]) * f;
    var y = pts[seg][1] + (pts[seg + 1][1] - pts[seg][1]) * f;
    var q = proj(rot(x, y, 1.4));
    var g = ctx.createRadialGradient(q.x, q.y, 0, q.x, q.y, 7 * zoom);
    g.addColorStop(0, 'rgba(125,211,252,0.9)');
    g.addColorStop(1, 'rgba(125,211,252,0)');
    ctx.fillStyle = g;
    ctx.beginPath();
    ctx.arc(q.x, q.y, 7 * zoom, 0, Math.PI * 2);
    ctx.fill();
  }

  function drawLed(x, y, color, level) {
    if (level <= 0.03) return;
    var p = proj(rot(x, y, 1.4));
    var r = (2.8 + level * 3.0) * zoom;
    var g = ctx.createRadialGradient(p.x, p.y, 0, p.x, p.y, r * 2.4);
    g.addColorStop(0, hexA(color, Math.min(1, 0.35 + level)));
    g.addColorStop(0.35, hexA(color, 0.35 + level * 0.45));
    g.addColorStop(1, hexA(color, 0));
    ctx.globalAlpha = 0.35 + level * 0.6;
    ctx.fillStyle = g;
    ctx.beginPath();
    ctx.arc(p.x, p.y, r * 2.4, 0, Math.PI * 2);
    ctx.fill();
    ctx.globalAlpha = 1;
    ctx.beginPath();
    ctx.arc(p.x, p.y, Math.max(1.1, r * 0.42), 0, Math.PI * 2);
    ctx.fillStyle = hexA(color, 0.85);
    ctx.fill();
  }

  function render(t) {
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, cssW, cssH);

    zoom = Math.min(cssW / 500, cssH / 310) * 1.10;
    ox = cssW / 2;
    oy = cssH / 2 + 4;

    var bg = ctx.createRadialGradient(ox, oy, 10, ox, oy, Math.max(cssW, cssH) * 0.62);
    bg.addColorStop(0, 'rgba(56,189,248,0.10)');
    bg.addColorStop(0.55, 'rgba(56,189,248,0.03)');
    bg.addColorStop(1, 'rgba(0,0,0,0)');
    ctx.fillStyle = bg;
    ctx.fillRect(0, 0, cssW, cssH);

    var sh = proj(rot(0, 26, -40));
    ctx.save();
    ctx.translate(sh.x, sh.y);
    ctx.scale(1, 0.34);
    var sg = ctx.createRadialGradient(0, 0, 4, 0, 0, 210 * zoom);
    sg.addColorStop(0, 'rgba(2,6,16,0.55)');
    sg.addColorStop(1, 'rgba(2,6,16,0)');
    ctx.fillStyle = sg;
    ctx.beginPath();
    ctx.arc(0, 0, 210 * zoom, 0, Math.PI * 2);
    ctx.fill();
    ctx.restore();

    drawPart(P[0], false);
    for (var ti = 0; ti < traces.length; ti++) {
      lineOnBoard(traces[ti], 'rgba(56,189,248,0.16)', 1.1);
    }
    var scanX = -BOARD_W / 2 + ((t * 0.06) % BOARD_W);
    lineOnBoard([[scanX, -BOARD_D / 2 + 8], [scanX, BOARD_D / 2 - 8]],
      'rgba(125,211,252,0.22)', 2.4);

    boardText('野火', -168, -112, 30, 'rgba(240,246,255,0.82)');
    boardText('STM32F407', -66, 38, 15, 'rgba(125,211,252,0.72)');
    boardText('霸天虎', 74, 104, 21, 'rgba(240,246,255,0.62)');
    boardText('FIRE', 146, 118, 12, 'rgba(148,163,184,0.55)');
    boardText('ESP8266', 100, -96, 10, 'rgba(148,163,184,0.9)');
    boardText('UART', -212, -52, 9, 'rgba(148,163,184,0.9)');
    boardText('ETH', 120, -84, 9, 'rgba(148,163,184,0.9)');

    for (var hi2 = 0; hi2 < holes.length; hi2++) {
      var hp = proj(rot(holes[hi2][0], holes[hi2][1], 0.9));
      ctx.beginPath();
      ctx.arc(hp.x, hp.y, 4.2 * zoom, 0, Math.PI * 2);
      ctx.fillStyle = 'rgba(2,6,16,0.85)';
      ctx.fill();
      ctx.strokeStyle = 'rgba(148,163,184,0.35)';
      ctx.lineWidth = 1;
      ctx.stroke();
    }

    var comps = [];
    for (var ci = 1; ci < P.length; ci++) {
      var c = P[ci];
      comps.push({ part: c, depth: rot(c.cx, c.cy, c.z0 + c.h / 2).z });
    }
    comps.sort(function (a, b) { return a.depth - b.depth; });
    for (var ci2 = 0; ci2 < comps.length; ci2++) {
      drawPart(comps[ci2].part, true);
    }

    var ethActive = modState.eth.link && (t < modState.eth.activeUntil);
    var uartActive = t < modState.uart.activeUntil;
    var wifiState = modState.wifi.state;
    var wifiOk = (wifiState === 'ok');
    var wifiConnecting = (wifiState === 'connecting' || wifiState === 'pending');

    /* 电源灯 */
    drawLed(-120, 116, '#34d399', 0.55 + 0.45 * Math.abs(Math.sin(t * 0.0022)));

    /* ETH：LINK 绿/红，ACT 有流量时琥珀闪 */
    drawLed(156, -70, modState.eth.link ? '#34d399' : '#f87171',
      modState.eth.link ? 0.85 : 1);
    drawLed(168, -70, ethActive ? '#fbbf24' : '#64748b', ethActive ? 1 : 0.12);

    /* ESP8266：PWR / LINK / DATA */
    drawLed(26, -112, '#34d399', 0.75);
    if (wifiOk) {
      drawLed(40, -112, '#34d399', 0.5 + 0.5 * Math.sin(t * 0.0025));
      drawLed(54, -112, '#38bdf8', 0.35 + 0.65 * Math.abs(Math.sin(t * 0.0018)));
    } else if (wifiConnecting) {
      drawLed(40, -112, '#fbbf24', (Math.sin(t * 0.012) > 0) ? 1 : 0.08);
      drawLed(54, -112, '#38bdf8', 0.1);
    } else if (wifiState === 'fail') {
      drawLed(40, -112, '#f87171', 1);
      drawLed(54, -112, '#38bdf8', 0.08);
    } else {
      drawLed(40, -112, '#64748b', 0.2);
      drawLed(54, -112, '#38bdf8', 0.08);
    }

    /* UART：TX/RX 有活动时闪 */
    drawLed(-204, -38, '#34d399', uartActive ? 1 : 0.4);
    drawLed(-194, -38, '#38bdf8', uartActive ? 1 : 0.12);
    for (var pi = 0; pi < traces.length; pi++) {
      if (pi % 2 === 0) {
        traceParticle(traces[pi], ((t * 0.00008) + pi * 0.13) % 1);
      }
    }
  }

  function resize() {
    var r = canvas.getBoundingClientRect();
    cssW = Math.max(1, Math.round(r.width));
    cssH = Math.max(1, Math.round(r.height));
    dpr = Math.min(2, window.devicePixelRatio || 1);
    canvas.width = Math.round(cssW * dpr);
    canvas.height = Math.round(cssH * dpr);
  }

  function isVisible() {
    var home = document.getElementById('home');
    if (document.hidden) return false;
    if (home && home.classList.contains('hidden')) return false;
    var r = canvas.getBoundingClientRect();
    return r.width > 20 && r.height > 20;
  }

  function frame(now) {
    rafId = 0;
    if (!isVisible()) return;
    if (!lastT) lastT = now;
    var dt = Math.min(64, now - lastT);
    lastT = now;
    if (!dragging) {
      if (autoSpin && !reduced) yaw += 0.00022 * dt;
      yaw += velYaw;
      pitch += velPitch;
      velYaw *= 0.94;
      velPitch *= 0.9;
    }
    if (pitch < 0.08) pitch = 0.08;
    if (pitch > 1.12) pitch = 1.12;
    render(now);
    rafId = requestAnimationFrame(frame);
  }

  function start() {
    if (rafId) return;
    if (!isVisible()) return;
    lastT = 0;
    resize();
    rafId = requestAnimationFrame(frame);
  }

  function stop() {
    if (rafId) cancelAnimationFrame(rafId);
    rafId = 0;
  }

  canvas.addEventListener('pointerdown', function (e) {
    dragging = true;
    lastX = e.clientX;
    lastY = e.clientY;
    velYaw = 0;
    velPitch = 0;
    if (canvas.setPointerCapture) {
      try { canvas.setPointerCapture(e.pointerId); } catch (err) { /* ignore */ }
    }
    start();
  });

  canvas.addEventListener('pointermove', function (e) {
    if (!dragging) return;
    var dx = e.clientX - lastX;
    var dy = e.clientY - lastY;
    lastX = e.clientX;
    lastY = e.clientY;
    yaw += dx * 0.008;
    pitch += dy * 0.005;
    if (pitch < 0.08) pitch = 0.08;
    if (pitch > 1.12) pitch = 1.12;
    velYaw = dx * 0.0016;
    velPitch = dy * 0.0008;
    render(performance.now());
  });

  function endDrag() {
    dragging = false;
  }
  canvas.addEventListener('pointerup', endDrag);
  canvas.addEventListener('pointercancel', endDrag);
  canvas.addEventListener('pointerleave', function () { if (dragging) endDrag(); });
  canvas.addEventListener('dblclick', function () {
    yaw = -0.62;
    pitch = 0.50;
    velYaw = 0;
    velPitch = 0;
  });

  window.addEventListener('resize', function () {
    resize();
    if (!rafId) start();
  });
  document.addEventListener('visibilitychange', function () {
    if (document.hidden) stop();
    else start();
  });

  function setAutoSpin(on) {
    autoSpin = !!on && !reduced;
    if (autoSpin) {
      start();
    }
  }

  function getAutoSpin() {
    return autoSpin;
  }

  window.boardShowcase = {
    start: start,
    stop: stop,
    setModules: setModules,
    setAutoSpin: setAutoSpin,
    getAutoSpin: getAutoSpin
  };
  setInterval(function () {
    if (!rafId && isVisible()) start();
  }, 1200);

  resize();
  start();
})();


/* 板卡自动旋转按钮：默认关闭，点击后持续旋转 */
function toggleBoardSpin() {
  var btn = document.getElementById('boardSpinBtn');
  if (!window.boardShowcase || !window.boardShowcase.setAutoSpin) {
    return;
  }
  var on = !window.boardShowcase.getAutoSpin();
  window.boardShowcase.setAutoSpin(on);
  if (btn) {
    btn.classList.toggle('active', on);
    btn.setAttribute('aria-pressed', on ? 'true' : 'false');
    btn.textContent = on ? '停止旋转' : '自动旋转';
  }
}
