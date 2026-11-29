import React, { useState, useEffect, useRef } from 'react';
import { Header } from './components/Header';
import { History, Play, Pause, SkipForward, StepForward, ArrowRight, X } from 'lucide-react';
import { FootprintChart } from './chart/FootprintChart';
import { SettingsModal } from './components/SettingsModal';
import { SymbolSearchModal } from './components/SymbolSearchModal';

import { mergeCandles } from './services/candles';
import { wsService } from './services/wsClient';
import { parseReplayTime, REPLAY_SPEEDS, ReplaySpeed } from './services/replay';
import {
  Candle,
  EngineStats,
  ClusterDisplayMode,
  ChartThemeSettings,
  defaultChartTheme,
  IndicatorHeights,
  defaultIndicatorHeights,
  ChartTemplate,
  BUILTIN_TEMPLATES
} from './types';

export const App: React.FC = () => {
  const streamRef = useRef({ symbol: 'EURUSD', timeframe: 60 });
  const [candles, setCandles] = useState<Candle[]>([]);
  const [replayCandles, setReplayCandles] = useState<Candle[]>([]);
  const [replayMode, setReplayMode] = useState(false);
  const [replayPopoverOpen, setReplayPopoverOpen] = useState(false);
  const replayPopoverRef = useRef<HTMLDivElement>(null);
  const [replayDate, setReplayDate] = useState('');
  const [replayPlaying, setReplayPlaying] = useState(false);
  const replayPlayingRef = useRef(false);
  const [replaySpeed, setReplaySpeed] = useState<ReplaySpeed>(1);
  const replayRequestId = useRef(0);
  const replayLoadId = useRef(0);
  const replayLoadPending = useRef(false);
  const replayPendingStep = useRef<number | null>(null);
  const [replayTimeError, setReplayTimeError] = useState(false);
  const updateReplayPlaying = (playing: boolean) => { replayPlayingRef.current = playing; setReplayPlaying(playing); };
  const [replayLoading, setReplayLoading] = useState(false);
  const [replayStatus, setReplayStatus] = useState({ position: 0, total: 0, time_msc: 0, day_start: 0 });
  const [replayProgress, setReplayProgress] = useState({ minutes: 0, source: 0, received: 0, elapsed_ms: 0 });
  const replayProgressAt = useRef(0);
  const [replayError, setReplayError] = useState('');
  const [replayTime, setReplayTime] = useState('00:00');
  const [timelineSecond, setTimelineSecond] = useState(0);
  const timelineDragging = useRef(false);
  const [replayInfo, setReplayInfo] = useState({ symbol: '', timeframe: 60, tickSize: 0.0001 });
  const [stats, setStats] = useState<EngineStats | null>(null);

  const [currentSymbol, setCurrentSymbol] = useState<string>('EURUSD');
  const [tickSize, setTickSize] = useState<number>(0.0001);
  const [timeframe, setTimeframe] = useState<number>(() => {
    try {
      const saved = localStorage.getItem('deltaorl_timeframe');
      if (saved) {
        const val = parseInt(saved, 10);
        if (val > 0 && val <= 86400) return val;
      }
    } catch (_) {}
    return 60;
  });
  const [clusterMode, setClusterMode] = useState<ClusterDisplayMode>('VOLUME');

  const [showCVD, setShowCVD] = useState<boolean>(false);
  const [showRSI, setShowRSI] = useState<boolean>(false);
  const [showStochastic, setShowStochastic] = useState<boolean>(false);
  const [showValueArea, setShowValueArea] = useState<boolean>(false);
  const [showVerticalVolume, setShowVerticalVolume] = useState<boolean>(true);
  const [showHorizontalProfile, setShowHorizontalProfile] = useState<boolean>(true);

  // Indicator Panel Heights (Adjustable by user)
  const [indicatorHeights, setIndicatorHeights] = useState<IndicatorHeights>(() => {
    try {
      const saved = localStorage.getItem('deltaorl_indicator_heights');
      if (saved) return { ...defaultIndicatorHeights, ...JSON.parse(saved) };
    } catch (_) {}
    return defaultIndicatorHeights;
  });

  const handleIndicatorHeightsChange = (newHeights: IndicatorHeights) => {
    setIndicatorHeights(newHeights);
    try {
      localStorage.setItem('deltaorl_indicator_heights', JSON.stringify(newHeights));
    } catch (_) {}
  };

  const [isConnected, setIsConnected] = useState<boolean>(false);
  const [isSettingsOpen, setIsSettingsOpen] = useState<boolean>(false);
  const [isSymbolSearchOpen, setIsSymbolSearchOpen] = useState<boolean>(false);

  // Custom visual theme & cluster numbers settings with localStorage persistence
  const [chartTheme, setChartTheme] = useState<ChartThemeSettings>(() => {
    try {
      const saved = localStorage.getItem('deltaorl_theme_bw');
      if (saved) return { ...defaultChartTheme, ...JSON.parse(saved) };
    } catch (_) {}
    return defaultChartTheme;
  });

  const handleSaveChartTheme = (newTheme: ChartThemeSettings) => {
    setChartTheme(newTheme);
    try {
      localStorage.setItem('deltaorl_theme_bw', JSON.stringify(newTheme));
    } catch (_) {}
  };

  // Template Management (Delta River Style)
  const [templates, setTemplates] = useState<ChartTemplate[]>(() => {
    try {
      const saved = localStorage.getItem('deltaorl_templates');
      if (saved) {
        const parsed = JSON.parse(saved);
        if (Array.isArray(parsed) && parsed.length > 0) return parsed;
      }
    } catch (_) {}
    return BUILTIN_TEMPLATES;
  });

  const [activeTemplateId, setActiveTemplateId] = useState<string>(() => {
    try {
      const saved = localStorage.getItem('deltaorl_active_template');
      if (saved) return saved;
    } catch (_) {}
    return 'delta-river-classic';
  });

  const [settingsInitialTab, setSettingsInitialTab] = useState<'TEMPLATES' | 'APPEARANCE' | 'MT5'>('TEMPLATES');

  const handleApplyTemplate = (tpl: ChartTemplate) => {
    setActiveTemplateId(tpl.id);
    setChartTheme({ ...defaultChartTheme, ...tpl.theme });
    if (tpl.showCVD !== undefined) setShowCVD(tpl.showCVD);
    if (tpl.showRSI !== undefined) setShowRSI(tpl.showRSI);
    if (tpl.showStochastic !== undefined) setShowStochastic(tpl.showStochastic);
    if (tpl.showVerticalVolume !== undefined) setShowVerticalVolume(tpl.showVerticalVolume);
    if (tpl.showHorizontalProfile !== undefined) setShowHorizontalProfile(tpl.showHorizontalProfile);
    if (tpl.showValueArea !== undefined) setShowValueArea(tpl.showValueArea);
    if (tpl.indicatorHeights) {
      setIndicatorHeights(tpl.indicatorHeights);
      try {
        localStorage.setItem('deltaorl_indicator_heights', JSON.stringify(tpl.indicatorHeights));
      } catch (_) {}
    }
    if (tpl.clusterMode) {
      setClusterMode(tpl.clusterMode);
    }
    try {
      localStorage.setItem('deltaorl_active_template', tpl.id);
      localStorage.setItem('deltaorl_theme_bw', JSON.stringify(tpl.theme));
    } catch (_) {}
  };

  const handleSaveTemplate = (name: string, description?: string) => {
    const newTpl: ChartTemplate = {
      id: `custom-${Date.now()}`,
      name: name.trim(),
      description: description?.trim() || 'Користувацький шаблон',
      isCustom: true,
      createdAt: Date.now(),
      theme: { ...chartTheme },
      indicatorHeights: { ...indicatorHeights },
      clusterMode, showCVD, showRSI, showStochastic, showVerticalVolume, showHorizontalProfile, showValueArea
    };

    const updated = [newTpl, ...templates];
    setTemplates(updated);
    setActiveTemplateId(newTpl.id);
    try {
      localStorage.setItem('deltaorl_templates', JSON.stringify(updated));
      localStorage.setItem('deltaorl_active_template', newTpl.id);
    } catch (_) {}
  };

  const handleDeleteTemplate = (id: string) => {
    const updated = templates.filter(t => t.id !== id);
    setTemplates(updated);
    if (activeTemplateId === id) {
      handleApplyTemplate(BUILTIN_TEMPLATES[0]);
    }
    try {
      localStorage.setItem('deltaorl_templates', JSON.stringify(updated));
    } catch (_) {}
  };

  // Imbalance parameters
  const [imbalanceRatio, setImbalanceRatio] = useState<number>(3.0);
  const [imbalanceMinVol, setImbalanceMinVol] = useState<number>(1.0);

  const [detectedTerminals, setDetectedTerminals] = useState<import('./types').MT5TerminalInfo[]>([]);
  const [loadStatus, setLoadStatus] = useState<string | null>(null);
  const [eaInstallStatus, setEaInstallStatus] = useState<string | null>(null);

  useEffect(() => {
    const unsubscribers: (() => void)[] = [];
    // 1. Connection status
    unsubscribers.push(wsService.onConnectionChange((connected) => {
      setIsConnected(connected);
      if (!connected) { replayPendingStep.current = null; setStats(null); setReplayLoading(false); updateReplayPlaying(false); setReplayError('З’єднання з ядром втрачено'); }
      if (connected) {
        try {
          const savedTf = parseInt(localStorage.getItem('deltaorl_timeframe') || '', 10);
          if (savedTf > 0 && savedTf <= 86400) wsService.setTimeframe(savedTf);
        } catch (_) {}
      }
    }));

    unsubscribers.push(wsService.onReplaySnapshot(data => {
      if (!data.replay_status || data.replay_status.load_request_id === undefined) {
        if (replayLoadPending.current) { replayLoadPending.current = false; setReplayLoading(false); setReplayError('Оновіть і перезапустіть ядро для завантаження Replay.'); }
        return;
      }
      if (data.replay_status.load_request_id !== replayLoadId.current) return;
      const initialSnapshot = replayLoadPending.current;
      replayLoadPending.current = false;
      setReplayInfo({ symbol: data.symbol, timeframe: data.timeframe, tickSize: data.tick_size });
      setReplayCandles(mergeCandles([], data.candles));
      if (data.replay_status) {
        setReplayStatus(data.replay_status);
        if (!timelineDragging.current) setTimelineSecond(Math.max(0, Math.min(86399, Math.floor((data.replay_status.time_msc - data.replay_status.day_start) / 1000))));
        if (initialSnapshot) setReplayTime(new Date(data.replay_status.time_msc).toISOString().slice(11, 16));
      }
      setReplayLoading(false);
    }));
    unsubscribers.push(wsService.onReplayProgress(data => { replayProgressAt.current = Date.now(); setReplayProgress(data); }));
    unsubscribers.push(wsService.onReplayStatus(data => {
      if (data.load_request_id !== replayLoadId.current || replayLoadPending.current) return;
      if (data.step_request_id === replayPendingStep.current) replayPendingStep.current = null;
      setReplayStatus(data);
      if (!timelineDragging.current) setTimelineSecond(Math.max(0, Math.min(86399, Math.floor((data.time_msc - data.day_start) / 1000))));
      if (data.position >= data.total) updateReplayPlaying(false);
    }));
    unsubscribers.push(wsService.onReplayError(data => { replayPendingStep.current = null; setReplayLoading(false); updateReplayPlaying(false); setReplayError(data.msg); }));

    // 2. Snapshot (Receives historical candles)
    unsubscribers.push(wsService.onSnapshot((data) => {
      streamRef.current = { symbol: data.symbol, timeframe: data.timeframe };
      setCurrentSymbol(data.symbol);
      setTickSize(data.tick_size);
      setTimeframe(data.timeframe);
      setCandles(mergeCandles([], data.candles));
    }));

    unsubscribers.push(wsService.onHistoryChunk(data => {
      if (data.replay) {
        if (replayLoadPending.current) return;
        setReplayCandles(previous => mergeCandles(previous, data.candles));
      } else if (data.symbol === streamRef.current.symbol && data.timeframe === streamRef.current.timeframe) {
        setCandles(previous => mergeCandles(previous, data.candles));
      }
    }));

    // 3. Candle update (live 30 FPS updates)
    unsubscribers.push(wsService.onCandleUpdate((data) => {
      if (data.symbol !== streamRef.current.symbol || (data.timeframe && data.timeframe !== streamRef.current.timeframe)) return;
      setCandles(prev => mergeCandles(prev, data.candles ?? [data.candle]));
    }));

    // 4. Engine Stats
    unsubscribers.push(wsService.onStats((newStats) => {
      setStats(newStats);
      if (newStats.symbol) setCurrentSymbol(newStats.symbol);
      if (newStats.tick_size) setTickSize(newStats.tick_size);
      if (newStats.timeframe) setTimeframe(newStats.timeframe);
    }));

    // 5. Detected MT5 Terminals
    unsubscribers.push(wsService.onMT5Terminals((terms) => {
      setDetectedTerminals(terms);
    }));

    // 6. MT5 Connect / Load Result
    unsubscribers.push(wsService.onMT5LoadResult((res) => {
      if (res.count > 0) {
        setLoadStatus(`✓ MT5 Direct: ${res.msg || `Підключення для ${res.symbol} успішно активне!`}`);
      } else {
        setLoadStatus(res.msg || `Не вдалося підключитися для ${res.symbol}. Перевірте шлях до terminal64.exe.`);
      }
    }));

    // 7. Install EA Result
    unsubscribers.push(wsService.onInstallEAResult((res) => {
      if (res.success) {
        setEaInstallStatus(`✓ Радник DeltaBridge.mq5 успішно встановлено в: ${res.destination}`);
      } else {
        setEaInstallStatus('Помилка: не знайдено папку MQL5/Experts у вказаному каталозі.');
      }
    }));
    unsubscribers.push(wsService.onError(res => { replayPendingStep.current = null; setLoadStatus(res.msg); setReplayLoading(false); updateReplayPlaying(false); setReplayError(res.msg); }));
    return () => unsubscribers.forEach(unsubscribe => unsubscribe());
  }, []);

  useEffect(() => {
    if (!replayLoading) return;
    const timer = window.setInterval(() => {
      if (Date.now() - replayProgressAt.current > 75000) {
        wsService.cancelReplay(); setReplayLoading(false); updateReplayPlaying(false);
        setReplayError('Немає відповіді ядра протягом 75 секунд. Перевірте з’єднання та журнал MT5.');
      }
    }, 1000);
    return () => window.clearInterval(timer);
  }, [replayLoading]);

  useEffect(() => {
    if (!replayMode || !replayPlaying || replayLoading) return;
    const timer = window.setInterval(() => {
      if (!replayPlayingRef.current || replayPendingStep.current !== null) return;
      const requestId = ++replayRequestId.current;
      replayPendingStep.current = requestId;
      wsService.replayStep(replaySpeed === 'MAX' ? 8192 : replaySpeed, requestId);
    }, replaySpeed === 'MAX' ? 16 : 100);
    return () => window.clearInterval(timer);
  }, [replayMode, replayPlaying, replayLoading, replaySpeed]);

  const handleSymbolChange = (sym: string) => {
    wsService.setSymbol(sym);
  };

  const handleTimeframeChange = (tf: number) => {
    if (replayMode) { updateReplayPlaying(false); wsService.replayTimeframe(tf); return; }
    try {
      localStorage.setItem('deltaorl_timeframe', tf.toString());
    } catch (_) {}
    wsService.setTimeframe(tf);
  };

  const handleSaveImbalance = (ratio: number, minVol: number) => {
    setImbalanceRatio(ratio);
    setImbalanceMinVol(minVol);
    wsService.setImbalance(ratio, minVol);
  };

  useEffect(() => {
    if (!replayPopoverOpen) return;
    const handlePointerDown = (event: PointerEvent) => {
      if (!replayPopoverRef.current?.contains(event.target as Node)) setReplayPopoverOpen(false);
    };
    const handleKeyDown = (event: KeyboardEvent) => {
      if (event.key === 'Escape') setReplayPopoverOpen(false);
    };
    window.addEventListener('pointerdown', handlePointerDown, true);
    window.addEventListener('keydown', handleKeyDown);
    return () => {
      window.removeEventListener('pointerdown', handlePointerDown, true);
      window.removeEventListener('keydown', handleKeyDown);
    };
  }, [replayPopoverOpen]);

  const handleReplayTimeSeek = () => {
    const second = parseReplayTime(replayTime);
    if (second === null) { setReplayTimeError(true); return; }
    if (replayLoading || !replayMode || !replayStatus.total) return;
    setReplayTimeError(false);
    updateReplayPlaying(false);
    wsService.replaySeek(second);
  };

  const displayedCandles = replayMode ? replayCandles : candles;
  const latestCandle = displayedCandles.length > 0 ? displayedCandles[displayedCandles.length - 1] : null;

  return (
    <div className="app-container">
      {/* Top Navigation & Controls */}
      <Header
        replayControl={
          <div className="replay-menu" ref={replayPopoverRef}>
            <button className={`replay-trigger ${replayMode ? 'active' : ''}`} onClick={() => setReplayPopoverOpen(!replayPopoverOpen)} aria-expanded={replayPopoverOpen} aria-haspopup="dialog">
              <History size={12} /> Replay
            </button>
            {replayPopoverOpen && <div className="replay-popover" role="dialog" aria-label="Historical Replay">
              <div className="replay-popover-heading">
                <div><strong>Historical Replay</strong><span>Історія ринку · UTC</span></div>
                <button className="replay-icon-button" aria-label="Закрити" onClick={() => setReplayPopoverOpen(false)}><X size={14} /></button>
              </div>
              <div className="replay-fields">
                <label>Дата<input type="date" value={replayDate} onChange={e => setReplayDate(e.target.value)} /></label>
                <label>Час UTC<input type="text" inputMode="numeric" placeholder="HH:MM" maxLength={5} aria-label="Час Replay UTC" aria-invalid={replayTimeError} value={replayTime} onChange={e => { setReplayTime(e.target.value); setReplayTimeError(false); }} onKeyDown={e => { if (e.key === 'Enter') { e.preventDefault(); handleReplayTimeSeek(); } }} /></label>
              </div>
              <div className="replay-actions">
                <button className="replay-primary" disabled={!replayDate || replayLoading || !isConnected} onClick={() => {
                  const second = parseReplayTime(replayTime);
                  if (second === null) { setReplayTimeError(true); return; }
                  setReplayTimeError(false);
                  replayLoadId.current += 1; replayLoadPending.current = true;
                  replayProgressAt.current = Date.now(); setReplayMode(true); updateReplayPlaying(false); setReplayLoading(true); setReplayError('');
                  setReplayCandles([]); setReplayStatus({ position: 0, total: 0, time_msc: 0, day_start: 0 }); setTimelineSecond(0); setReplayProgress({ minutes: 0, source: 0, received: 0, elapsed_ms: 0 }); wsService.loadReplay(replayDate, second, replayLoadId.current);
                }}>Завантажити</button>
                <button className="replay-secondary" disabled={replayLoading || !replayMode || !replayStatus.total} onClick={handleReplayTimeSeek}>Перейти <ArrowRight size={12} /></button>
              </div>
              {replayTimeError && <div className="replay-error" role="alert">Введіть час у форматі HH:MM (00:00–23:59 UTC).</div>}
              {replayLoading && <div className="replay-progress" role="status">
                <div className="replay-progress-label"><span>Завантаження історії</span><span>{replayProgress.minutes} / 1440 хв</span></div>
                <progress max={1440} value={Math.min(1440, replayProgress.minutes)} />
                <div className="replay-progress-details">MT5: {replayProgress.source} · Отримано: {replayProgress.received} · {Math.floor(replayProgress.elapsed_ms / 1000)} с</div>
                <button className="replay-cancel" onClick={() => wsService.cancelReplay()}>Скасувати</button>
              </div>}
              {replayError && <div className="replay-error" role="alert">{replayError}</div>}
            </div>}
          </div>
        }
        currentSymbol={replayMode ? replayInfo.symbol || currentSymbol : currentSymbol}
        onOpenSymbolSearch={() => setIsSymbolSearchOpen(true)}
        timeframe={replayMode ? replayInfo.timeframe : timeframe}
        onTimeframeChange={handleTimeframeChange}
        clusterMode={clusterMode}
        onClusterModeChange={setClusterMode}
        showCVD={showCVD}
        onToggleCVD={() => setShowCVD(!showCVD)}
        showRSI={showRSI}
        onToggleRSI={() => setShowRSI(!showRSI)}
        showStochastic={showStochastic}
        onToggleStochastic={() => setShowStochastic(!showStochastic)}
        showValueArea={showValueArea}
        onToggleValueArea={() => setShowValueArea(!showValueArea)}
        showVerticalVolume={showVerticalVolume}
        onToggleVerticalVolume={() => setShowVerticalVolume(!showVerticalVolume)}
        showHorizontalProfile={showHorizontalProfile}
        onToggleHorizontalProfile={() => setShowHorizontalProfile(!showHorizontalProfile)}
        stats={stats}
        isConnected={isConnected}
        onOpenSettings={(tab) => {
          if (tab) setSettingsInitialTab(tab);
          setIsSettingsOpen(true);
        }}
        templates={templates}
        activeTemplateId={activeTemplateId}
        onApplyTemplate={handleApplyTemplate}
        onSaveTemplate={(name) => handleSaveTemplate(name)}
      />

      {replayMode && <div className="replay-toolbar">
        <span className="replay-mode-label">REPLAY</span>
        <button className="replay-toolbar-button" aria-label={replayPlaying ? 'Пауза' : 'Пуск'} title={replayPlaying ? 'Пауза' : 'Пуск'} disabled={replayLoading || replayStatus.position >= replayStatus.total} onClick={() => updateReplayPlaying(!replayPlaying)}>{replayPlaying ? <Pause size={13} /> : <Play size={13} />}</button>
        <button className="replay-toolbar-button" aria-label="Крок по тіках" title="Крок по тіках" disabled={replayLoading || replayPlaying || replayStatus.position >= replayStatus.total} onClick={() => wsService.replayStep()}><StepForward size={13} /></button>
        <button className="replay-toolbar-button" aria-label="Крок по свічці" title="Крок по свічці" disabled={replayLoading || replayPlaying || replayStatus.position >= replayStatus.total} onClick={() => wsService.replayCandleStep()}><SkipForward size={13} /></button>
        <div className="replay-speeds" role="group" aria-label="Швидкість Replay">
          {REPLAY_SPEEDS.map(speed => <button key={speed} className={replaySpeed === speed ? 'active' : ''} aria-pressed={replaySpeed === speed} onClick={() => setReplaySpeed(speed)}>{speed === 'MAX' ? speed : `${speed}×`}</button>)}
        </div>
        <input className="replay-timeline" type="range" aria-label="Часова шкала Replay UTC" min={0} max={86399} step={1} value={timelineSecond}
          disabled={replayLoading || !replayStatus.total}
          onPointerDown={() => { timelineDragging.current = true; updateReplayPlaying(false); }}
          onChange={e => setTimelineSecond(Number(e.target.value))}
          onPointerUp={e => { timelineDragging.current = false; wsService.replaySeek(Number(e.currentTarget.value)); }}
          onKeyUp={e => wsService.replaySeek(Number(e.currentTarget.value))} />
        <span className="replay-time">{new Date((replayStatus.day_start || 0) + timelineSecond * 1000).toISOString().slice(11, 19)} UTC</span>
        <span className="replay-ticks">{replayLoading ? 'Завантаження…' : `Тік ${replayStatus.position} / ${replayStatus.total}`}</span>
        <button className="replay-live" onClick={() => { if (replayLoading) wsService.cancelReplay(); setReplayMode(false); updateReplayPlaying(false); }}>LIVE</button>
      </div>}

      {/* Main Full-Screen Footprint & Volume Workspace */}
      <div className="workspace-grid">
        <div style={{ flex: 1, position: 'relative', display: 'flex', flexDirection: 'column', width: '100%', height: '100%' }}>
          {/* Simulator Notice when MT5 is not connected */}
          {!replayMode && isConnected && !stats?.mt5_connected && (
            <div style={{
              position: 'absolute',
              top: '32px',
              left: '50%',
              transform: 'translateX(-50%)',
              zIndex: 30,
              background: 'rgba(18, 22, 30, 0.90)',
              border: '1px solid #2B3346',
              borderRadius: '4px',
              padding: '4px 12px',
              display: 'flex',
              alignItems: 'center',
              gap: '8px',
              fontSize: '11px',
              color: '#CBD5E1',
              backdropFilter: 'blur(8px)',
              pointerEvents: 'none'
            }}>
              <span>{stats?.demo ? "Демонстраційні дані — MT5 не підключено" : `MT5: ${stats?.mt5_status || "Connecting"} — очікування котирувань DeltaBridge`}</span>
            </div>
          )}

          {/* Quick HUD Overlay */}
          {latestCandle && (
            <div className="chart-header-overlay" style={{
              position: 'absolute',
              top: '6px',
              left: showHorizontalProfile ? '108px' : '10px',
              zIndex: 5,
              display: 'flex',
              gap: '6px',
              alignItems: 'center',
              pointerEvents: 'none'
            }}>
              <div className="metric-tag" style={{ background: 'rgba(12, 15, 20, 0.85)', border: '1px solid #1F2532', padding: '2px 8px', borderRadius: '3px', fontSize: '10.5px' }}>
                <span style={{ color: '#64748B', marginRight: 4 }}>ЦІНА:</span>
                <span style={{ color: '#FFFFFF', fontWeight: 700 }}>{latestCandle.c.toFixed(tickSize < 0.001 ? 5 : 2)}</span>
              </div>
              <div className="metric-tag" style={{ background: 'rgba(12, 15, 20, 0.85)', border: '1px solid #1F2532', padding: '2px 8px', borderRadius: '3px', fontSize: '10.5px' }}>
                <span style={{ color: '#64748B', marginRight: 4 }}>ДЕЛЬТА:</span>
                <span style={{ color: latestCandle.d >= 0 ? '#CBD5E1' : '#94A3B8', fontWeight: 700 }}>
                  {latestCandle.d >= 0 ? '+' : ''}{latestCandle.d.toFixed(1)}
                </span>
              </div>
              <div className="metric-tag" style={{ background: 'rgba(12, 15, 20, 0.85)', border: '1px solid #1F2532', padding: '2px 8px', borderRadius: '3px', fontSize: '10.5px' }}>
                <span style={{ color: '#64748B', marginRight: 4 }}>{latestCandle.unclassified_updates === undefined || latestCandle.unclassified_updates > 0 ? 'ОБ’ЄМ БЕЗ ПРАПОРЦІВ:' : 'TICK VOLUME:'}</span>
                <span style={{ color: '#FFFFFF', fontWeight: 700 }}>{latestCandle.v.toFixed(1)}</span>
              </div>
              <div className="metric-tag" style={{ background: 'rgba(12, 15, 20, 0.85)', border: '1px solid #1F2532', padding: '2px 8px', borderRadius: '3px', fontSize: '10.5px' }}>
                <span style={{ color: '#64748B', marginRight: 4 }}>ОНОВЛЕННЯ КОТИРУВАНЬ:</span>
                <span style={{ color: '#FFFFFF', fontWeight: 700 }}>{latestCandle.quote_updates ?? '—'}</span>
              </div>
              <div className="metric-tag" style={{ background: 'rgba(12, 15, 20, 0.85)', border: '1px solid #1F2532', padding: '2px 8px', borderRadius: '3px', fontSize: '10.5px' }}>
                <span style={{ color: '#64748B', marginRight: 4 }}>SELL (ОЦІНКА):</span>
                <span style={{ color: '#E2E8F0', fontWeight: 600 }}>
                  {latestCandle.bv !== undefined ? latestCandle.bv.toFixed(1) : ((latestCandle.v - latestCandle.d) * 0.5).toFixed(1)}
                </span>
              </div>
              <div className="metric-tag" style={{ background: 'rgba(12, 15, 20, 0.85)', border: '1px solid #1F2532', padding: '2px 8px', borderRadius: '3px', fontSize: '10.5px' }}>
                <span style={{ color: '#64748B', marginRight: 4 }}>BUY (ОЦІНКА):</span>
                <span style={{ color: '#E2E8F0', fontWeight: 600 }}>
                  {latestCandle.av !== undefined ? latestCandle.av.toFixed(1) : ((latestCandle.v + latestCandle.d) * 0.5).toFixed(1)}
                </span>
              </div>
              <div className="metric-tag" style={{ background: 'rgba(12, 15, 20, 0.85)', border: '1px solid #1F2532', padding: '2px 8px', borderRadius: '3px', fontSize: '10.5px' }}>
                <span style={{ color: '#64748B', marginRight: 4 }}>POC:</span>
                <span style={{ color: '#D4AF37', fontWeight: 700 }}>
                  {latestCandle.poc.toFixed(tickSize < 0.001 ? 5 : 2)}
                </span>
              </div>
            </div>
          )}

          <FootprintChart
            candles={displayedCandles}
            replayMode={replayMode}
            tickSize={replayMode ? replayInfo.tickSize : tickSize}
            symbol={replayMode ? replayInfo.symbol : currentSymbol}
            timeframe={replayMode ? replayInfo.timeframe : timeframe}
            displayMode={clusterMode}
            showCVD={showCVD}
            showRSI={showRSI}
            showStochastic={showStochastic}
            showValueArea={showValueArea}
            showHorizontalProfile={showHorizontalProfile}
            showVerticalVolume={showVerticalVolume}
            indicatorHeights={indicatorHeights}
            onIndicatorHeightsChange={handleIndicatorHeightsChange}
            chartTheme={chartTheme}
          />
        </div>
      </div>

      {/* Bottom Status Bar */}
      <footer className="footer-bar" style={{ height: '22px', padding: '0 10px', fontSize: '10px' }}>
        <div className="footer-left" style={{ gap: '12px' }}>
          <span>СИМВОЛ: <strong style={{ color: '#FFFFFF' }}>{currentSymbol}</strong></span>
          <span>КРОК ЦІНИ: <strong style={{ color: '#CBD5E1' }}>{tickSize}</strong></span>
          <span>ТАЙМФРЕЙМ: <strong style={{ color: '#FFFFFF' }}>{timeframe < 60 ? `${timeframe}s` : (timeframe < 3600 ? `${Math.round(timeframe / 60)}m` : (timeframe < 86400 ? `${Math.round(timeframe / 3600)}H` : `${Math.round(timeframe / 86400)}D`))}</strong></span>
          <span>{replayMode ? 'СВІЧОК REPLAY' : 'СВІЧОК'}: <strong style={{ color: '#CBD5E1' }}>{displayedCandles.length}</strong></span>
          <span style={{ color: '#4A5568' }}>| Колесо: переміщення по історії | Ctrl+Колесо: масштаб кластерів | Права шкала: розтягування ціни</span>
        </div>
        <div className="footer-right" style={{ gap: '12px' }}>
          <span>CVD: <strong style={{ color: '#FFFFFF' }}>{replayMode ? (latestCandle?.cvd.toFixed(1) || '0.0') : (stats?.cvd.toFixed(1) || '0.0')}</strong></span>
          <span>C++ CORE: <strong style={{ color: isConnected ? '#FFFFFF' : '#64748B' }}>{isConnected ? 'ONLINE (127.0.0.1:9191)' : 'CONNECTING...'}</strong></span>
        </div>
      </footer>

      {/* Quantower Symbol Search Modal */}
      <SymbolSearchModal
        isOpen={isSymbolSearchOpen}
        onClose={() => setIsSymbolSearchOpen(false)}
        currentSymbol={currentSymbol}
        onSelectSymbol={handleSymbolChange}
      />

      {/* Settings Modal (Appearance, Colors, Numbers, MT5, Indicator Heights) */}
      <SettingsModal
        isOpen={isSettingsOpen}
        onClose={() => setIsSettingsOpen(false)}
        initialTab={settingsInitialTab}
        chartTheme={chartTheme}
        onSaveChartTheme={handleSaveChartTheme}
        indicatorHeights={indicatorHeights}
        onSaveIndicatorHeights={handleIndicatorHeightsChange}
        templates={templates}
        activeTemplateId={activeTemplateId}
        onApplyTemplate={handleApplyTemplate}
        onSaveTemplate={handleSaveTemplate}
        onDeleteTemplate={handleDeleteTemplate}
        currentRatio={imbalanceRatio}
        currentMinVol={imbalanceMinVol}
        onSaveImbalance={handleSaveImbalance}
        detectedTerminals={detectedTerminals}
        currentSymbol={currentSymbol}
        isMT5Connected={isConnected && Boolean(stats?.mt5_connected)}
        brokerInfo={stats?.broker}
        ticksPerSec={stats?.ticks_per_sec || 0}
        onConnectMT5={(path) => {
          setLoadStatus('Підключення до MT5...');
          wsService.loadMT5Path(path, currentSymbol);
        }}
        onInstallEA={(path) => {
          wsService.installEA(path);
        }}
        loadStatus={loadStatus}
        eaInstallStatus={eaInstallStatus}
      />
    </div>
  );
};

export default App;
