<!-- SPDX-License-Identifier: Apache-2.0 -->
<script setup lang="ts">
import { useData } from 'vitepress';
import { computed, onBeforeUnmount, ref } from 'vue';

const CONTACT_EMAIL = 'contact@nsx-lang.org';

const { lang } = useData();

const localeKey = computed<'ja' | 'en' | 'zh'>(() => {
  const tag = (lang.value ?? '').toLowerCase();
  if (tag.startsWith('en')) return 'en';
  if (tag.startsWith('zh')) return 'zh';
  return 'ja';
});

const ui = computed(() => {
  if (localeKey.value === 'en') {
    return {
      directLabel: 'Direct Email',
      copyAddress: 'Copy address',
      copiedAddress: 'Copied!',
      categoryLabel: 'Category',
      categories: [
        { value: 'General', label: 'General inquiry' },
        { value: 'Bug / Spec', label: 'Bug or specification report' },
        { value: 'Security', label: 'Security report' },
        { value: 'Partnership / Other', label: 'Press, partnership, or other' },
      ],
      nameLabel: 'Name / Affiliation (optional)',
      namePlaceholder: 'e.g., Jane Doe / Example Lab',
      subjectLabel: 'Subject',
      subjectPlaceholder: 'Brief summary of your inquiry',
      messageLabel: 'Message',
      messagePlaceholder: 'Enter your message here...',
      submitBtn: 'Open Email Client',
      copyDraftBtn: 'Copy Draft',
      copiedDraft: 'Draft copied!',
      copyFailed: 'Could not access clipboard. Please copy manually.',
      note: 'This form does not transmit data to any third-party server. Clicking "Open Email Client" opens your local mail app pre-filled to contact@nsx-lang.org. If you use webmail, click "Copy Draft" instead.',
      namePrefix: 'Name / Affiliation: ',
      draftToPrefix: 'To: ',
      draftSubjectPrefix: 'Subject: ',
    };
  }
  if (localeKey.value === 'zh') {
    return {
      directLabel: '直接联系邮箱',
      copyAddress: '复制邮箱',
      copiedAddress: '已复制',
      categoryLabel: '咨询类别',
      categories: [
        { value: '一般咨询', label: '一般咨询' },
        { value: '缺陷/规范反馈', label: '缺陷或规范反馈' },
        { value: '安全报告', label: '安全问题报告' },
        { value: '合作/媒体/其他', label: '合作、媒体或其他' },
      ],
      nameLabel: '姓名 / 机构（选填）',
      namePlaceholder: '例：张三 / Example Lab',
      subjectLabel: '主题',
      subjectPlaceholder: '请简要概括咨询内容',
      messageLabel: '详细内容',
      messagePlaceholder: '请输入咨询详情...',
      submitBtn: '打开邮件客户端发送',
      copyDraftBtn: '复制草稿',
      copiedDraft: '已复制草稿',
      copyFailed: '无法访问剪贴板，请手动复制。',
      note: '本表单不会将任何内容发送至第三方服务器。点击“打开邮件客户端发送”将启动本地邮件应用并自动填写收件人 contact@nsx-lang.org；若使用网页邮箱，请点击“复制草稿”。',
      namePrefix: '姓名 / 机构：',
      draftToPrefix: '收件人：',
      draftSubjectPrefix: '主题：',
    };
  }
  return {
    directLabel: '直接連絡メールアドレス',
    copyAddress: 'アドレスをコピー',
    copiedAddress: 'コピーしました',
    categoryLabel: 'お問い合わせ種別',
    categories: [
      { value: '一般', label: '一般のお問い合わせ' },
      { value: '不具合・仕様', label: '不具合・仕様に関するご連絡' },
      { value: 'セキュリティ', label: 'セキュリティに関するご報告' },
      { value: '取材・連携・その他', label: '取材・連携・その他' },
    ],
    nameLabel: 'お名前・ご所属（任意）',
    namePlaceholder: '例：山田 太郎 / 〇〇大学・〇〇株式会社',
    subjectLabel: '件名',
    subjectPlaceholder: 'お問い合わせの概要を入力してください',
    messageLabel: 'お問い合わせ内容',
    messagePlaceholder: 'お問い合わせの詳細を入力してください...',
    submitBtn: 'メールソフトを開いて送信',
    copyDraftBtn: '下書きをコピー',
    copiedDraft: '下書きをコピーしました',
    copyFailed: 'クリップボードへのコピーに失敗しました。手動でコピーしてください。',
    note: '本フォームは入力内容を外部サーバーへ送信しません。「メールソフトを開いて送信」を押すと、宛先 contact@nsx-lang.org・件名・本文が入力された状態でメールソフトが起動します。Webメールをご利用の場合は「下書きをコピー」をお使いください。',
    namePrefix: 'お名前・ご所属：',
    draftToPrefix: '宛先：',
    draftSubjectPrefix: '件名：',
  };
});

const categoryIdx = ref(0);
const senderName = ref('');
const subjectText = ref('');
const messageText = ref('');
const addressStatus = ref('');
const draftStatus = ref('');

let addressTimer: ReturnType<typeof setTimeout> | undefined;
let draftTimer: ReturnType<typeof setTimeout> | undefined;

onBeforeUnmount(() => {
  if (addressTimer !== undefined) clearTimeout(addressTimer);
  if (draftTimer !== undefined) clearTimeout(draftTimer);
});

const selectedCategoryValue = computed(() => {
  const list = ui.value.categories;
  return (list[categoryIdx.value] ?? list[0])!.value;
});

function buildSubjectAndBody(): { subject: string; body: string } {
  const cleanSubject = subjectText.value.trim();
  const fullSubject = `[NSX / ${selectedCategoryValue.value}] ${cleanSubject}`;
  const bodyLines: string[] = [];
  const cleanName = senderName.value.trim();
  if (cleanName) {
    bodyLines.push(`${ui.value.namePrefix}${cleanName}`, '');
  }
  const normalizedMessage = messageText.value.trim().replace(/\r?\n/g, '\r\n');
  bodyLines.push(normalizedMessage);
  return {
    subject: fullSubject,
    body: bodyLines.join('\r\n'),
  };
}

function buildMailtoHref(): string {
  const { subject, body } = buildSubjectAndBody();
  return `mailto:${CONTACT_EMAIL}?subject=${encodeURIComponent(subject)}&body=${encodeURIComponent(body)}`;
}

async function copyText(text: string): Promise<boolean> {
  if (typeof navigator === 'undefined' || !navigator.clipboard?.writeText) {
    return false;
  }
  try {
    await navigator.clipboard.writeText(text);
    return true;
  } catch {
    return false;
  }
}

async function copyAddress(): Promise<void> {
  const ok = await copyText(CONTACT_EMAIL);
  addressStatus.value = ok ? ui.value.copiedAddress : ui.value.copyFailed;
  if (addressTimer !== undefined) clearTimeout(addressTimer);
  addressTimer = setTimeout(() => {
    addressStatus.value = '';
  }, 2500);
}

async function copyDraft(): Promise<void> {
  const { subject, body } = buildSubjectAndBody();
  const plainBody = body.replace(/\r\n/g, '\n');
  const fullDraft = `${ui.value.draftToPrefix}${CONTACT_EMAIL}\n${ui.value.draftSubjectPrefix}${subject}\n\n${plainBody}`;
  const ok = await copyText(fullDraft);
  draftStatus.value = ok ? ui.value.copiedDraft : ui.value.copyFailed;
  if (draftTimer !== undefined) clearTimeout(draftTimer);
  draftTimer = setTimeout(() => {
    draftStatus.value = '';
  }, 2500);
}

function handleSubmit(): void {
  if (typeof window === 'undefined') return;
  window.location.href = buildMailtoHref();
}
</script>

<template>
  <div class="nsx-contact-wrapper" data-testid="nsx-contact-section">
    <div class="nsx-contact-direct-card">
      <div class="nsx-contact-direct-info">
        <span class="nsx-contact-direct-label">{{ ui.directLabel }}</span>
        <a
          class="nsx-contact-email-link"
          :href="`mailto:${CONTACT_EMAIL}`"
          data-testid="nsx-contact-email-link"
        >{{ CONTACT_EMAIL }}</a>
      </div>
      <div class="nsx-contact-direct-actions">
        <button
          type="button"
          class="nsx-contact-btn-secondary"
          data-testid="nsx-copy-email-btn"
          @click="copyAddress"
        >
          {{ addressStatus || ui.copyAddress }}
        </button>
      </div>
    </div>

    <form
      class="nsx-contact-form"
      data-testid="nsx-contact-form"
      @submit.prevent="handleSubmit"
    >
      <div class="nsx-contact-row">
        <div class="nsx-contact-field">
          <label for="nsx-contact-category">{{ ui.categoryLabel }}</label>
          <select id="nsx-contact-category" v-model.number="categoryIdx">
            <option
              v-for="(cat, idx) in ui.categories"
              :key="cat.value"
              :value="idx"
            >
              {{ cat.label }}
            </option>
          </select>
        </div>

        <div class="nsx-contact-field">
          <label for="nsx-contact-name">{{ ui.nameLabel }}</label>
          <input
            id="nsx-contact-name"
            v-model="senderName"
            type="text"
            :placeholder="ui.namePlaceholder"
            autocomplete="name"
          />
        </div>
      </div>

      <div class="nsx-contact-field">
        <label for="nsx-contact-subject">{{ ui.subjectLabel }}</label>
        <input
          id="nsx-contact-subject"
          v-model="subjectText"
          type="text"
          :placeholder="ui.subjectPlaceholder"
          required
        />
      </div>

      <div class="nsx-contact-field">
        <label for="nsx-contact-message">{{ ui.messageLabel }}</label>
        <textarea
          id="nsx-contact-message"
          v-model="messageText"
          rows="6"
          :placeholder="ui.messagePlaceholder"
          required
        />
      </div>

      <div class="nsx-contact-actions">
        <button
          type="submit"
          class="nsx-contact-btn-primary"
          data-testid="nsx-contact-submit-btn"
        >
          {{ ui.submitBtn }}
        </button>
        <button
          type="button"
          class="nsx-contact-btn-secondary"
          data-testid="nsx-copy-draft-btn"
          @click="copyDraft"
        >
          {{ draftStatus || ui.copyDraftBtn }}
        </button>
      </div>

      <p class="nsx-contact-note">{{ ui.note }}</p>
    </form>
  </div>
</template>

<style scoped>
.nsx-contact-wrapper {
  display: flex;
  flex-direction: column;
  gap: 18px;
  margin-top: 16px;
}

.nsx-contact-direct-card {
  display: flex;
  flex-wrap: wrap;
  align-items: center;
  justify-content: space-between;
  gap: 12px 16px;
  padding: 14px 18px;
  border: 1px solid var(--vp-c-brand-soft);
  border-left: 4px solid var(--vp-c-brand-1);
  border-radius: 10px;
  background: var(--vp-c-bg-soft);
}

.nsx-contact-direct-info {
  display: flex;
  flex-direction: column;
  gap: 4px;
}

.nsx-contact-direct-label {
  font-size: 0.8rem;
  color: var(--vp-c-text-2);
}

.nsx-contact-email-link {
  font-family: var(--vp-font-family-mono);
  font-size: 1.05rem;
  font-weight: 600;
  color: var(--vp-c-brand-1);
  text-decoration: none;
}

.nsx-contact-email-link:hover {
  text-decoration: underline;
}

.nsx-contact-form {
  display: flex;
  flex-direction: column;
  gap: 14px;
  padding: 18px 20px;
  border: 1px solid var(--vp-c-divider);
  border-radius: 10px;
  background: var(--vp-c-bg-soft);
}

.nsx-contact-row {
  display: grid;
  grid-template-columns: repeat(auto-fit, minmax(220px, 1fr));
  gap: 14px;
}

.nsx-contact-field {
  display: flex;
  flex-direction: column;
  gap: 6px;
}

.nsx-contact-field label {
  font-size: 0.88rem;
  font-weight: 600;
  color: var(--vp-c-text-1);
}

.nsx-contact-field input,
.nsx-contact-field select,
.nsx-contact-field textarea {
  width: 100%;
  padding: 9px 12px;
  border: 1px solid var(--vp-c-divider);
  border-radius: 8px;
  background: var(--vp-c-bg);
  color: var(--vp-c-text-1);
  font-size: 0.92rem;
  font-family: inherit;
  line-height: 1.5;
  box-sizing: border-box;
}

.nsx-contact-field input:focus,
.nsx-contact-field select:focus,
.nsx-contact-field textarea:focus {
  outline: none;
  border-color: var(--vp-c-brand-1);
  box-shadow: 0 0 0 2px var(--vp-c-brand-soft);
}

.nsx-contact-actions {
  display: flex;
  flex-wrap: wrap;
  gap: 10px;
  margin-top: 4px;
}

.nsx-contact-btn-primary {
  display: inline-flex;
  align-items: center;
  justify-content: center;
  padding: 9px 18px;
  border: none;
  border-radius: 8px;
  background: var(--vp-c-brand-2);
  color: #ffffff;
  font-size: 0.92rem;
  font-weight: 600;
  cursor: pointer;
  transition: background-color 0.16s ease;
}

.nsx-contact-btn-primary:hover {
  background: var(--vp-c-brand-1);
}

.nsx-contact-btn-secondary {
  display: inline-flex;
  align-items: center;
  justify-content: center;
  padding: 8px 14px;
  border: 1px solid var(--vp-c-divider);
  border-radius: 8px;
  background: var(--vp-c-bg);
  color: var(--vp-c-text-1);
  font-size: 0.88rem;
  font-weight: 500;
  cursor: pointer;
  transition: border-color 0.16s ease, color 0.16s ease;
}

.nsx-contact-btn-secondary:hover {
  border-color: var(--vp-c-brand-1);
  color: var(--vp-c-brand-1);
}

.nsx-contact-note {
  margin: 2px 0 0;
  font-size: 0.82rem;
  line-height: 1.55;
  color: var(--vp-c-text-2);
}
</style>
