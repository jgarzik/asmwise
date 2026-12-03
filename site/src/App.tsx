import { useEffect, useState } from "react";
import { ArchitectureSection } from "./components/ArchitectureSection";
import { CodeShowcase } from "./components/CodeShowcase";
import { ComparisonSection } from "./components/ComparisonSection";
import { Footer } from "./components/Footer";
import { HeroSection } from "./components/HeroSection";
import { Navbar } from "./components/Navbar";
import { ResourcesSection } from "./components/ResourcesSection";
import { VerifiersSection } from "./components/VerifiersSection";

type Theme = "dark" | "light";

const STORAGE_KEY = "asmwise-theme";

function getInitialTheme(): Theme {
  try {
    const stored = window.localStorage.getItem(STORAGE_KEY);
    if (stored === "dark" || stored === "light") {
      return stored;
    }
  } catch {
    // Ignore storage access errors in restricted browsing contexts.
  }
  return "dark";
}

export function App() {
  const [theme, setTheme] = useState<Theme>(getInitialTheme);

  useEffect(() => {
    document.documentElement.dataset.theme = theme;
    const metaThemeColor = document.querySelector('meta[name="theme-color"]');
    if (metaThemeColor) {
      metaThemeColor.setAttribute("content", theme === "dark" ? "#090b0e" : "#f8f6f1");
    }
    try {
      window.localStorage.setItem(STORAGE_KEY, theme);
    } catch {
      // Ignore storage access errors.
    }
  }, [theme]);

  const toggleTheme = () => {
    setTheme((prev) => (prev === "dark" ? "light" : "dark"));
  };

  return (
    <div className="min-h-screen bg-[var(--bg-canvas)] text-[var(--ink-primary)]">
      <a
        href="#main-content"
        className="sr-only focus:not-sr-only focus:fixed focus:top-3 focus:left-3 focus:z-50 focus:rounded-lg focus:bg-[var(--accent-gold)] focus:px-4 focus:py-2 focus:text-sm focus:font-semibold focus:text-[var(--accent-gold-ink)]"
      >
        Skip to content
      </a>

      <Navbar theme={theme} onToggleTheme={toggleTheme} />

      <main id="main-content">
        <HeroSection />
        <CodeShowcase />
        <VerifiersSection />
        <ComparisonSection />
        <ArchitectureSection />
        <ResourcesSection />
      </main>

      <Footer />
    </div>
  );
}
